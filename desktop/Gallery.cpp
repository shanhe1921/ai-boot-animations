// SPDX-License-Identifier: GPL-3.0-only
#include "Panels.h"
#include "GlassPane.h"
#include "GalleryView.h"
#include "VideoLibrary.h"

#include <QAbstractListModel>
#include <QCache>
#include <QButtonGroup>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFileSystemWatcher>
#include <QEvent>
#include <QFile>
#include <QFontMetrics>
#include <QIcon>
#include <QFutureWatcher>
#include <QListView>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QScreen>
#include <QPixmap>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <functional>
#include <utility>

namespace boot {
namespace {
const QSize posterLimit(1080, 680);
const QSize thumbSize(192, 108);

bool sameVideo(const QFileInfo &a, const QFileInfo &b) {
    return a.filePath() == b.filePath() && a.size() == b.size() && a.lastModified() == b.lastModified();
}

bool matchesSnapshot(const QString &folder, const QFileInfo &original) {
    const QFileInfo current(original.filePath());
    return inLibrary(folder, current) && sameVideo(current, original);
}

QStringList invalidVideos(const QString &folder, const QList<QFileInfo> &files, const std::atomic_bool &stop) {
    QStringList invalid;
    for (const auto &file : files) {
        if (stop.load()) break;
        if (!matchesSnapshot(folder, file)) invalid.append(file.filePath());
    }
    return invalid;
}

// A custom folder can contain thousands of files. Only visible rows request
// display data, and the thumbnail cache is independent of the file count.
class WallpaperModel final : public QAbstractListModel {
    QCache<int, QPixmap> icons{48};
public:
    struct Usage {
        QString intro;
        QString loop;
    };
    QList<QFileInfo> files;
    std::array<Usage, apps.size()> activePaths;
    std::array<Usage, apps.size()> pendingPaths;

    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(files.size()); }

    QVariant data(const QModelIndex &cell, int role) const override {
        if (!cell.isValid() || cell.row() >= files.size()) return {};
        const auto &file = files.at(cell.row());
        if (role == Qt::DecorationRole) {
            if (const auto icon = icons.object(cell.row())) return *icon;
            return {};
        }
        if (role == Qt::DisplayRole) return file.completeBaseName();
        if (role == WallpaperDelegate::FileSize) return QLocale().formattedDataSize(file.size());
        if (role == Qt::ToolTipRole || role == Qt::AccessibleTextRole) {
            QStringList details{QDir::toNativeSeparators(file.filePath())};
            for (auto part : {WallpaperDelegate::FileSize, WallpaperDelegate::Active, WallpaperDelegate::Pending}) {
                const auto value = data(cell, part).toString();
                if (!value.isEmpty()) details << value;
            }
            return details.join('\n');
        }
        if (role != WallpaperDelegate::Active && role != WallpaperDelegate::Pending) return {};
        const auto &usagePaths = role == WallpaperDelegate::Active ? activePaths : pendingPaths;
        QString intro, loop;
        for (App app : apps) {
            const auto &paths = usagePaths[boot::index(app)];
            if (paths.intro.compare(file.filePath(), videoPathCase) == 0)
                intro = intro.isEmpty() ? name(app) : QString("两者");
            if (paths.loop.compare(file.filePath(), videoPathCase) == 0)
                loop = loop.isEmpty() ? name(app) : QString("两者");
        }
        QStringList usage;
        if (!intro.isEmpty()) usage << "开屏 " + intro;
        if (!loop.isEmpty()) usage << "循环 " + loop;
        if (usage.isEmpty()) return {};
        return (role == WallpaperDelegate::Active ? "使用中 · " : "待保存 · ") + usage.join(" / ");
    }

    void replaceFiles(QList<QFileInfo> videos) {
        beginResetModel();
        files = std::move(videos);
        icons.clear();
        endResetModel();
    }

    void updateUsage(const Profiles &profiles, const QHash<QString, QString> &resolved) {
        const auto resolve = [&resolved](const QString &path) {
            return path.isEmpty() ? QString() : resolved.value(path, QDir::cleanPath(path));
        };
        for (auto app : apps) {
            const auto i = boot::index(app);
            activePaths[i] = {resolve(profiles[i].introVideo), resolve(profiles[i].loopVideo)};
        }
        if (!files.isEmpty()) emit dataChanged(index(0), index(rowCount() - 1),
            {WallpaperDelegate::Active, WallpaperDelegate::Pending, Qt::ToolTipRole, Qt::AccessibleTextRole});
    }

    bool hasThumbnail(int row) const { return icons.contains(row); }

    void rememberThumbnail(int row, const QImage &frame) {
        if (icons.contains(row)) return;
        const auto small = frame.isNull() ? QImage() :
            frame.scaled(thumbSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        icons.insert(row, new QPixmap(QPixmap::fromImage(small)));
        emit dataChanged(index(row, 0), index(row, 0), {Qt::DecorationRole});
    }
};

class Gallery final : public QDialog {
    enum class Action { Preview, ApplyIntro, ApplyLoop, Remove };
    struct Choice {
        App app;
        VideoRole role;
        QFileInfo file;
    };
    struct ScanResult {
        Library library;
        QStringList invalid;
    };
    Controller &controller;
    const QString folder;
    QList<Choice> choices;
    WallpaperModel model;
    QHash<QString, QString> resolvedPaths;
    QListView *videoList = new QListView;
    QFileSystemWatcher changes;
    QTimer rescan;
    const std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    bool pendingReload = false;
    bool forceReload = false;
    bool validating = false;
    bool changedDuringValidation = false;
    bool confirming = false;
    QStackedWidget *area = new QStackedWidget;
    PosterView *still = new PosterView;
    QWidget *host = new QWidget;
    QButtonGroup targets{this};
    ScopeBar *scope;
    VideoLabel *selection = new VideoLabel;
    QLabel *empty = new QLabel("暂无可用的 MP4");
    QLabel *metadata = new QLabel;
    QPushButton *preview = new GlassButton("播放预览", QIcon::ThemeIcon::MediaPlaybackStart);
    QPushButton *applyIntro = new GlassButton("设为开屏", QIcon::ThemeIcon::MediaSkipForward);
    QPushButton *applyLoop = new GlassButton("设为循环背景", QIcon::ThemeIcon::MediaPlaylistRepeat);
    QPushButton *trash = new GlassButton("移到废纸篓", QIcon::ThemeIcon::EditDelete);
    QPushButton *finishButton = new GlassButton("完成");
    QLabel *status = new QLabel;
    QLabel *pendingStatus = new QLabel;
    QFutureWatcher<QImage> worker;
    int loading = -1;
    int shown = -1;
    bool fullSize = false;
    bool playable = false;
    bool previewPending = false;
    QHash<QString, QFileInfo> failedPreviews;
    bool reloading = false;
    bool discardFrame = false;
    bool pumpQueued = false;
    std::unique_ptr<Surface> player;

public:
    Gallery(QWidget *parent, Controller &c, int i)
        : QDialog(parent), controller(c), folder(c.videoDirectory()) {
        setWindowTitle("壁纸库");
        setAttribute(Qt::WA_DeleteOnClose);
        auto *surface = new GlassPane(this, GlassStyle::Frosted);
        auto *layout = new QVBoxLayout(surface);
        layout->setContentsMargins(22, 16, 22, 18);
        layout->setSpacing(12);
        auto *header = new QHBoxLayout;
        auto *title = new QLabel("壁纸库");
        title->setObjectName("title");
        header->addWidget(title);
        header->addSpacing(8);
        status->setObjectName("secondary");
        status->setWordWrap(true);
        status->setTextFormat(Qt::PlainText);
        header->addWidget(status, 1);
        auto *refresh = new GlassButton("刷新", QIcon::ThemeIcon::ViewRefresh);
        refresh->setShortcut(QKeySequence::Refresh);
        header->addWidget(refresh);
        surface->addGlass(refresh);
        layout->addLayout(header);
        auto *panes = new QHBoxLayout;
        panes->setSpacing(16);
        auto *collection = new QFrame;
        collection->setObjectName("card");
        collection->setMinimumWidth(286);
        auto *listLayout = new QVBoxLayout(collection);
        listLayout->setContentsMargins(6, 6, 6, 6);
        listLayout->addWidget(videoList);
        empty->setAlignment(Qt::AlignCenter);
        empty->setObjectName("secondary");
        empty->hide();
        listLayout->addWidget(empty);
        panes->addWidget(collection, 5);
        auto *inspector = new QFrame;
        inspector->setObjectName("card");
        auto *details = new QVBoxLayout(inspector);
        details->setContentsMargins(10, 10, 10, 12);
        details->setSpacing(10);
        panes->addWidget(inspector, 6);
        layout->addLayout(panes, 1);
        videoList->setModel(&model);
        videoList->setItemDelegate(new WallpaperDelegate(videoList));
        videoList->setAccessibleName("视频列表");
        videoList->setFrameShape(QFrame::NoFrame);
        videoList->setUniformItemSizes(true);
        videoList->setMouseTracking(true);
        videoList->viewport()->setAutoFillBackground(false);
        videoList->viewport()->installEventFilter(this);
        videoList->installEventFilter(this);
        videoList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        videoList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        videoList->setMinimumSize(272, 170);
        videoList->setSelectionMode(QAbstractItemView::SingleSelection);
        videoList->setEditTriggers(QAbstractItemView::NoEditTriggers);
        area->setMinimumSize(288, 136);
        host->setAttribute(Qt::WA_DontCreateNativeAncestors);
        host->setStyleSheet("background: #0e131e; border-radius: 16px;");
        still->setFrame({}, "正在读取壁纸…");
        area->addWidget(still);
        area->addWidget(host);
        details->addWidget(area, 1);
        auto *caption = new QHBoxLayout;
        caption->setContentsMargins(6, 0, 2, 0);
        caption->setSpacing(12);
        selection->setObjectName("heading");
        auto *description = new QVBoxLayout;
        description->setSpacing(3);
        description->addWidget(selection);
        metadata->setObjectName("secondary");
        metadata->setTextFormat(Qt::PlainText);
        description->addWidget(metadata);
        caption->addLayout(description, 1);
        caption->addWidget(preview);
        details->addLayout(caption);
        surface->addGlass(preview);
        scope = new ScopeBar(targets, inspector, i);
        scope->setAccessibleName("壁纸应用范围");
        details->addWidget(scope);
        surface->addGlass(scope);
        auto *assign = new QHBoxLayout;
        assign->setSpacing(8);
        for (auto *button : {applyIntro, applyLoop}) {
            button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            assign->addWidget(button, 1);
            surface->addGlass(button);
        }
        details->addLayout(assign);
        auto *divider = new QFrame;
        divider->setFixedHeight(1);
        divider->setObjectName("rule");
        layout->addWidget(divider);
        auto *actions = new QHBoxLayout;
        actions->setSpacing(10);
        trash->setObjectName("danger");
        trash->setToolTip("确认后将原文件移到废纸篓，此操作独立于待保存的选择。");
        actions->addWidget(trash);
        actions->addStretch();
        pendingStatus->setObjectName("secondary");
        pendingStatus->hide();
        actions->addWidget(pendingStatus);
        QPushButton *cancel = new GlassButton("取消");
        cancel->setToolTip("放弃待保存的选择并关闭壁纸库");
        finishButton->setObjectName("primary");
        for (auto *button : {cancel, finishButton}) {
            button->setMinimumWidth(84);
            button->setAutoDefault(false);
            actions->addWidget(button);
            surface->addGlass(button);
        }
        finishButton->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return));
        finishButton->setToolTip("保存所有待选项并关闭壁纸库");
        layout->addLayout(actions);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(finishButton, &QPushButton::clicked, this, &Gallery::accept);
        rescan.setSingleShot(true);
        rescan.setInterval(450);
        connect(&changes, &QFileSystemWatcher::directoryChanged, this, [this] {
            if (validating) changedDuringValidation = true;
            rescan.start();
        });
        connect(&rescan, &QTimer::timeout, this, [this] { reload(); });
        connect(refresh, &QPushButton::clicked, this, [this] { reload(true); });
        connect(videoList->selectionModel(), &QItemSelectionModel::currentRowChanged, this, [this] {
            stopPreview();
            still->setFrame({}, "正在读取封面…");
            shown = -1;
            playable = false;
            updateCaption();
            refreshButtons();
            pump();
        });
        connect(videoList->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { pump(); });
        connect(&worker, &QFutureWatcher<QImage>::finished, this, &Gallery::imageReady);
        connect(preview, &QPushButton::clicked, this, [this] {
            if (player) stopPreview();
            else checkSelection(Action::Preview);
        });
        preview->setToolTip("双击视频或在列表中按空格键播放或停止预览");
        connect(videoList, &QListView::doubleClicked, this, [this](const QModelIndex &item) {
            if (item == videoList->currentIndex()) preview->click();
        });
        connect(applyIntro, &QPushButton::clicked, this, [this] { checkSelection(Action::ApplyIntro); });
        connect(applyLoop, &QPushButton::clicked, this, [this] { checkSelection(Action::ApplyLoop); });
        connect(trash, &QPushButton::clicked, this, [this] { checkSelection(Action::Remove); });
        // Resolve legacy aliases once, without checking both profiles against
        // each row on the GUI thread. New selections already use library paths.
        QStringList paths;
        for (const auto &profile : controller.profiles()) {
            for (const auto &path : {profile.introVideo, profile.loopVideo})
                if (!path.isEmpty() && !paths.contains(path)) paths.append(path);
        }
        if (!paths.isEmpty()) {
            using Paths = QHash<QString, QString>;
            auto *resolve = new QFutureWatcher<Paths>(this);
            connect(resolve, &QFutureWatcher<Paths>::finished, this, [this, resolve] {
                resolvedPaths = resolve->result();
                resolve->deleteLater();
                updateUsage();
            });
            resolve->setFuture(QtConcurrent::run([paths] {
                Paths result;
                for (const auto &path : paths) {
                    const auto actual = QFileInfo(path).canonicalFilePath();
                    if (!actual.isEmpty() && actual != path) result.insert(path, actual);
                }
                return result;
            }));
        }
        const auto available = parent->screen()->availableGeometry().size();
        resize(QSize(972, 592).boundedTo(available - QSize(40, 80)));
        reload();
    }

    ~Gallery() override { cancelled->store(true); }

protected:
    void accept() override {
        if (validating || confirming || cancelled->load() || (previewPending && !choices.isEmpty())) return;
        if (choices.isEmpty()) {
            QDialog::accept();
            return;
        }
        if (reloading) return;
        stopPreview();
        status->setText("正在检查待保存的视频…");
        QList<QFileInfo> files;
        Selection loops;
        for (const auto &choice : std::as_const(choices)) {
            files.append(choice.file);
            if (choice.role == VideoRole::Loop) loops.append(choice.app);
        }
        validate(std::move(files), [this, loops] {
            if (!controller.save(proposedProfiles(), loops)) {
                status->setText("无法保存设置，请重试。");
                return;
            }
            if (!loops.isEmpty()) controller.preview(loops, false, true);
            QDialog::accept();
        });
    }

    void done(int result) override {
        cancelled->store(true);
        rescan.stop();
        stopPreview();
        QDialog::done(result);
    }

    void changeEvent(QEvent *event) override {
        QDialog::changeEvent(event);
        if (event->type() == QEvent::ActivationChange && !isActiveWindow()) stopPreview();
    }
    void keyPressEvent(QKeyEvent *event) override {
        // Never let Enter on Cancel or another focused action submit the draft.
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            auto *button = qobject_cast<QPushButton *>(focusWidget());
            if (button && !event->isAutoRepeat()) button->click();
            event->accept();
            return;
        }
        QDialog::keyPressEvent(event);
    }

    bool eventFilter(QObject *object, QEvent *event) override {
        if (object == videoList && event->type() == QEvent::KeyPress) {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->modifiers() == Qt::NoModifier && (key->key() == Qt::Key_Space ||
                key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)) {
                if (!key->isAutoRepeat()) preview->click();
                return true;
            }
        }
        if (object == videoList->viewport() && !pumpQueued &&
            (event->type() == QEvent::Show || event->type() == QEvent::Resize)) {
            pumpQueued = true;
            QTimer::singleShot(0, this, [this] {
                pumpQueued = false;
                if (!cancelled->load()) pump();
            });
        }
        return QDialog::eventFilter(object, event);
    }

private:
    void updateCaption() {
        const auto current = videoList->currentIndex();
        const auto name = current.data().toString();
        selection->setVideoText(name.isEmpty() ? QString("未选择视频") : name);
        selection->setToolTip(current.data(Qt::ToolTipRole).toString());
        selection->setAccessibleName(selection->toolTip());
        metadata->setText(current.isValid() ? "MP4  ·  " + current.data(WallpaperDelegate::FileSize).toString()
                                            : QString());
    }
    void refreshButtons() {
        const bool selected = videoList->currentIndex().row() >= 0 && !reloading && !validating;
        applyIntro->setEnabled(selected && playable && !previewPending);
        applyLoop->setEnabled(selected && playable && !previewPending);
        preview->setEnabled(selected);
        trash->setEnabled(selected);
        finishButton->setEnabled(!validating && (choices.isEmpty() || (!reloading && !previewPending)));
    }

    void reload(bool force = false) {
        if (reloading || confirming || validating) {
            pendingReload = true;
            forceReload = forceReload || force;
            return;
        }
        force = std::exchange(forceReload, false) || force;
        rescan.stop();
        pendingReload = false;
        reloading = true;
        status->setText("正在读取壁纸…");
        refreshButtons();
        QList<QFileInfo> pending;
        for (const auto &choice : std::as_const(choices)) pending.append(choice.file);
        auto *scan = new QFutureWatcher<ScanResult>(this);
        connect(scan, &QFutureWatcher<ScanResult>::finished, this, [this, scan, force] {
            scan->deleteLater();
            if (cancelled->load()) return;
            auto result = scan->result();
            auto &library = result.library;
            syncWatches(library);
            if (discardChoices(result.invalid))
                library.status += "  已清除失效的视频待选项，已保存设置未改变。";
            status->setText(library.status);
            videoList->setVisible(!library.files.isEmpty());
            empty->setVisible(library.files.isEmpty());
            if (library.files.isEmpty()) {
                still->setFrame({}, "暂无视频\n将 MP4 放入保存目录后刷新，或从 Steam 导入。");
                updateCaption();
            }
            if (pendingReload) rescan.start();
            // Unrelated writes to the same directory must not interrupt preview
            // or force another round of thumbnail decoding.
            if (!force && std::equal(model.files.cbegin(), model.files.cend(),
                                     library.files.cbegin(), library.files.cend(), sameVideo)) {
                reloading = false;
                refreshButtons();
                pump();
                return;
            }
            const int current = videoList->currentIndex().row();
            updateUsage();
            QString preferred;
            if (current >= 0 && current < model.files.size())
                preferred = model.files.at(current).filePath();
            if (preferred.isEmpty()) {
                for (auto app : selectedApps(targets.checkedId())) {
                    const auto &paths = model.activePaths[index(app)];
                    preferred = paths.loop.isEmpty() ? paths.intro : paths.loop;
                    if (!preferred.isEmpty()) break;
                }
            }
            const auto &videos = std::as_const(library.files);
            if (!failedPreviews.isEmpty()) {
                QHash<QString, QFileInfo> retained;
                for (const auto &video : videos) {
                    const auto failed = failedPreviews.constFind(video.filePath());
                    if (failed != failedPreviews.cend() && sameVideo(*failed, video))
                        retained.insert(video.filePath(), video);
                }
                failedPreviews.swap(retained);
            }
            int row = 0;
            for (int i = 0; i < videos.size(); ++i) {
                if (videos.at(i).filePath().compare(preferred, videoPathCase) == 0) {
                    row = i;
                    break;
                }
            }
            stopPreview();
            shown = -1;
            playable = false;
            // Keep an old frame invalid across any number of no-op rescans.
            discardFrame = loading >= 0;
            model.replaceFiles(std::move(library.files));
            if (model.rowCount()) {
                videoList->setCurrentIndex(model.index(row, 0));
                videoList->scrollTo(videoList->currentIndex());
                if (current < 0) videoList->setFocus(Qt::OtherFocusReason);
            }
            reloading = false;
            updateCaption();
            refreshButtons();
            pump();
        });
        scan->setFuture(QtConcurrent::run([root = folder, pending, stop = cancelled] {
            // A truncated scan alone cannot tell us whether a pending video is gone.
            return ScanResult{readLibrary(root, *stop), invalidVideos(root, pending, *stop)};
        }));
    }

    void syncWatches(Library &library) {
        const auto watched = changes.directories();
        QStringList remove, add;
        for (const auto &dir : watched)
            if (!library.directories.contains(dir)) remove.append(dir);
        for (const auto &dir : library.directories.keys())
            if (!watched.contains(dir)) add.append(dir);
        if (!remove.isEmpty()) changes.removePaths(remove);
        const auto failed = add.isEmpty() ? QStringList{} : changes.addPaths(add);
        if (!failed.isEmpty() || library.watchLimit)
            library.status += "  部分目录无法自动监听，可点“刷新”重新扫描。";
        for (const auto &dir : failed) add.removeAll(dir);
        if (add.isEmpty()) return;

        // A folder may have changed between enumeration and attaching its first watch.
        auto *check = new QFutureWatcher<bool>(this);
        connect(check, &QFutureWatcher<bool>::finished, this, [this, check] {
            if (check->result()) {
                if (validating) changedDuringValidation = true;
                rescan.start();
            }
            check->deleteLater();
        });
        check->setFuture(QtConcurrent::run([add, times = library.directories, stop = cancelled] {
            for (const auto &dir : add) {
                if (stop->load()) break;
                if (QFileInfo(dir).lastModified().toMSecsSinceEpoch() != times.value(dir)) return true;
            }
            return false;
        }));
    }

    // One native image generator, with a single selected poster and a bounded visible cache.
    void pump() {
        if (reloading || loading >= 0 || videoList->currentIndex().row() < 0 || !isVisible()
            || cancelled->load()) return;
        int row = videoList->currentIndex().row();
        fullSize = row != shown;
        if (!fullSize) {
            const auto viewport = videoList->viewport()->rect();
            row = videoList->indexAt(QPoint(viewport.center().x(), 0)).row();
            if (row < 0) return;
            int bottom = videoList->indexAt(QPoint(viewport.center().x(), viewport.bottom())).row();
            if (bottom < 0) bottom = model.rowCount() - 1;
            bottom = std::min(bottom, row + 31);
            while (row <= bottom && model.hasThumbnail(row)) ++row;
            if (row > bottom) return;
        }
        loading = row;
        // Request only one display-sized poster. Resizing repaints it directly.
        const auto size = fullSize ? (area->size() * area->devicePixelRatioF())
            .expandedTo(QSize(640, 360)).boundedTo(posterLimit) : thumbSize;
        worker.setFuture(QtConcurrent::run([root = folder, file = model.files.at(row), size, stop = cancelled] {
            return !stop->load() && inLibrary(root, file) ? poster(file.filePath(), size) : QImage();
        }));
    }

    void imageReady() {
        const int row = loading;
        loading = -1;
        // A scan leaves the current model intact until replaceFiles invalidates it.
        if (discardFrame || cancelled->load() || row < 0) {
            discardFrame = false;
            pump();
            return;
        }
        const auto frame = worker.result();
        if (fullSize && row == videoList->currentIndex().row()) {
            shown = row;
            if (!frame.isNull()) {
                playable = !failedPreviews.contains(model.files.at(row).filePath());
                still->setFrame(frame);
            } else still->setFrame({}, "无法读取封面，请先播放预览。");
            refreshButtons();
        }
        model.rememberThumbnail(row, frame);
        pump();
    }

    void validate(QList<QFileInfo> files, std::function<void()> onValid, bool retry = true) {
        validating = true;
        changedDuringValidation = false;
        // Let the list keep keyboard focus during I/O. checkSelection discards
        // an action if its row changed, and reload waits until validation ends.
        scope->setEnabled(false);
        refreshButtons();
        auto *check = new QFutureWatcher<QStringList>(this);
        connect(check, &QFutureWatcher<QStringList>::finished, this,
                [this, check, files, onValid = std::move(onValid), retry] {
            check->deleteLater();
            if (cancelled->load() || !isVisible()) return;
            const auto invalid = check->result();
            // A previously checked item may have changed while another was being
            // checked. Recheck once, without spinning on a busy download folder.
            if (changedDuringValidation && invalid.isEmpty() && retry) {
                validate(files, onValid, false);
                return;
            }
            validating = false;
            scope->setEnabled(true);
            refreshButtons();
            if (pendingReload) rescan.start();
            if (!invalid.isEmpty()) {
                const auto label = status->fontMetrics().elidedText(QFileInfo(invalid.first()).fileName(),
                                                                   Qt::ElideMiddle, 280);
                const auto message = discardChoices(invalid)
                    ? "已清除失效待选项，本次未保存。请核对后重试。"
                    : "请刷新后重新选择。";
                status->setText("“" + label + "”已移除或发生变化。" + message);
                return;
            }
            if (changedDuringValidation) {
                status->setText("视频目录仍在变化，请稍后重试。");
                return;
            }
            onValid();
        });
        check->setFuture(QtConcurrent::run([root = folder, files = std::move(files), stop = cancelled] {
            return invalidVideos(root, files, *stop);
        }));
    }

    void checkSelection(Action action) {
        const int row = videoList->currentIndex().row();
        if (validating || reloading || confirming || row < 0 || row >= model.rowCount()) return;
        const auto file = model.files.at(row);
        validate({file}, [this, action, row, file] {
            if (videoList->currentIndex().row() != row) return;
            switch (action) {
            case Action::Preview:
                if (isActiveWindow()) startPreview(file);
                break;
            case Action::ApplyIntro: selectVideo(VideoRole::Intro, file); break;
            case Action::ApplyLoop: selectVideo(VideoRole::Loop, file); break;
            case Action::Remove: removeSelected(file); break;
            }
        });
    }

    void stopPreview() {
        if (!player && !previewPending) return;
        player.reset();
        area->setCurrentWidget(still);
        preview->setText("播放预览");
        preview->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::MediaPlaybackStart));
        if (std::exchange(previewPending, false)) refreshButtons();
    }

    void previewFailed(const QFileInfo &file) {
        playable = false;
        const auto path = file.filePath();
        failedPreviews.insert(path, file);
        stopPreview();
        status->setText(discardChoices({path}) ? "预览失败，已清除该视频的待选项。可重新预览。"
                                              : "视频预览失败，请重试或选择其他视频。");
        refreshButtons();
    }

    void startPreview(const QFileInfo &file) {
        const auto path = file.filePath();
        area->setCurrentWidget(host);
        previewPending = true;
        refreshButtons();
        Callbacks callbacks;
        callbacks.ready = [this, path] {
            player->show(true);
            previewPending = false;
            if (failedPreviews.remove(path)) status->setText("预览已恢复，可重新选择用途。");
            playable = true;
            refreshButtons();
        };
        callbacks.ended = [this] { stopPreview(); };
        callbacks.failed = [this, file] { previewFailed(file); };
        player = openVideo(path, false, std::move(callbacks), host);
        if (!player) {
            previewFailed(file);
            return;
        }
        player->setVolume(0);
        player->setPlaying(true);
        preview->setText("停止预览");
        preview->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::MediaPlaybackStop));
    }

    bool discardChoices(const QStringList &paths) {
        if (paths.isEmpty()) return false;
        const auto removed = choices.removeIf([&paths](const Choice &choice) {
            return paths.contains(choice.file.filePath(), videoPathCase);
        });
        if (removed) updateUsage();
        return removed != 0;
    }

    Profiles proposedProfiles() const {
        // Confirmed removals can change the saved profiles while this dialog is open.
        auto proposed = controller.profiles();
        for (const auto &choice : choices) {
            auto &profile = proposed[index(choice.app)];
            if (choice.role == VideoRole::Intro) profile.introVideo = choice.file.filePath();
            else profile.loopVideo = choice.file.filePath();
        }
        return proposed;
    }

    void updateUsage() {
        model.pendingPaths = {};
        for (const auto &choice : std::as_const(choices)) {
            auto &paths = model.pendingPaths[index(choice.app)];
            if (choice.role == VideoRole::Intro) paths.intro = choice.file.filePath();
            else paths.loop = choice.file.filePath();
        }
        model.updateUsage(controller.profiles(), resolvedPaths);
        updateCaption();
        pendingStatus->setVisible(!choices.isEmpty());
        if (choices.isEmpty()) return;
        pendingStatus->setText(QString("待保存 %1 项").arg(choices.size()));
        QStringList details;
        for (const auto &choice : std::as_const(choices)) {
            const auto role = choice.role == VideoRole::Intro ? "开屏" : "循环背景";
            details << name(choice.app) + " · " + role + " · " + QDir::toNativeSeparators(choice.file.filePath());
        }
        pendingStatus->setToolTip(details.join('\n'));
    }

    void selectVideo(VideoRole role, const QFileInfo &file) {
        // A native player error can arrive while the filesystem check is pending.
        if (!playable || previewPending) return;
        for (auto app : selectedApps(targets.checkedId())) {
            choices.removeIf([app, role](const Choice &choice) {
                return choice.app == app && choice.role == role;
            });
            choices.append(Choice{app, role, file});
        }
        updateUsage();
        const auto usage = role == VideoRole::Intro ? " 的开屏。" : " 的循环背景。";
        status->setText("已暂选为 " + targets.checkedButton()->text() + usage);
    }

    void removeSelected(const QFileInfo &file) {
        const auto path = file.filePath();
        const auto old = controller.profiles();
        auto proposed = old;
        QStringList users;
        for (auto app : apps) {
            auto &profile = proposed[index(app)];
            const auto detach = [&](QString &source, const QString &role) {
                if (source.isEmpty() || (source.compare(path, videoPathCase) != 0 && QFileInfo(source) != file))
                    return;
                users << name(app) + " · " + role;
                source.clear();
            };
            detach(profile.introVideo, "开屏");
            detach(profile.loopVideo, "循环背景");
        }
        const auto selectedFile = [&path](const Choice &choice) {
            return choice.file.filePath().compare(path, videoPathCase) == 0;
        };
        QString warning = users.isEmpty() ? QString() :
            users.join("、") + " 正在使用该视频，移除后会清空对应选择。\n";
        if (std::any_of(choices.cbegin(), choices.cend(), selectedFile))
            warning += "这段视频的待选项也会清除。\n";
        QMessageBox prompt(QMessageBox::Question, "移除壁纸", {}, QMessageBox::Yes | QMessageBox::Cancel, this);
        prompt.setTextFormat(Qt::PlainText);
        prompt.setText(warning + "此操作会立即将原视频移到废纸篓，取消壁纸库选择不会撤销移除。确定继续？");
        prompt.setInformativeText(QDir::toNativeSeparators(path));
        prompt.setDefaultButton(QMessageBox::Cancel);
        confirming = true;
        const auto answer = prompt.exec();
        confirming = false;
        if (pendingReload) rescan.start();
        if (answer != QMessageBox::Yes || cancelled->load() || !isVisible()) return;
        if (!matchesSnapshot(folder, file)) {
            status->setText("文件已变化，未移除视频。请刷新壁纸库。");
            return;
        }
        stopPreview();
        Selection resume;
        for (auto app : apps) {
            if (old[index(app)].loopVideo != proposed[index(app)].loopVideo && controller.looping(app))
                resume.append(app);
        }
        if (!users.isEmpty() && !controller.save(proposed)) {
            status->setText("无法保存设置，未移除视频。");
            return;
        }
        if (!QFile::moveToTrash(path)) {
            if (!users.isEmpty() && !controller.save(old))
                status->setText("无法移到废纸篓，原设置恢复失败，请重新选择视频。");
            else {
                const auto message = resume.isEmpty() ? QString() : controller.preview(resume, false);
                status->setText("无法将视频移到废纸篓。" + message);
            }
            updateUsage();
            return;
        }
        choices.removeIf(selectedFile);
        updateUsage();
        reload();
    }
};
} // namespace

QDialog *openGallery(QWidget *parent, Controller &controller, int scope) {
    auto *gallery = new Gallery(parent, controller, scope);
    gallery->open();
    return gallery;
}
} // namespace boot
