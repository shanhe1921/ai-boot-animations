// SPDX-License-Identifier: GPL-3.0-only
#include "Panels.h"
#include "GlassPane.h"
#include "VideoLibrary.h"
#include "workshop/Workshop.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QShowEvent>
#include <QSlider>
#include <QTemporaryFile>
#include <QTextOption>
#include <QVBoxLayout>
#include <QWindow>
#include <QtConcurrent/QtConcurrentRun>

namespace boot {
Selection selectedApps(int scope) {
    if (scope == 0) return {App::Codex};
    if (scope == 1) return {App::Antigravity};
    return {App::Codex, App::Antigravity};
}

namespace {
struct VideoRow {
    VideoRole role;
    QString title;
    VideoLabel *status = new VideoLabel;
    GlassButton *clear = new GlassButton("清除");
};

class SettingsWindow final : public QWidget {
    Controller &controller;
    GlassPane *surface = nullptr;
    QVBoxLayout *shellLayout = nullptr;
    QHBoxLayout *headerLayout = nullptr;
    ScopeBar *selectorBar = nullptr;
    QHBoxLayout *actionsLayout = nullptr;
    QScrollArea *scroll = new QScrollArea;
    QVBoxLayout *rowsLayout = nullptr;
    QMetaObject::Connection workAreaChanged, scaleChanged;
    QButtonGroup scope{this};
    QButtonGroup paletteGroup{this};
    QFrame *videoCard = new QFrame;
    QFrame *options = new QFrame;
    QFrame *libraryCard = new QFrame;
    QFrame *appearanceCard = new QFrame;
    GlassSwitch *intro = new GlassSwitch("启动时播放开屏");
    GlassSwitch *loop = new GlassSwitch("启动时保留循环背景");
    QButtonGroup inactive{this};
    QSlider *opacity = new QSlider(Qt::Horizontal);
    QSlider *volume = new QSlider(Qt::Horizontal);
    QLabel *opacityText = new QLabel;
    QLabel *volumeText = new QLabel;
    VideoRow introRow{VideoRole::Intro, "开屏视频"};
    VideoRow loopRow{VideoRole::Loop, "循环背景"};
    QLabel *directoryLabel = new QLabel;
    QPlainTextEdit *directoryPath = new QPlainTextEdit;
    GlassButton *defaultDirectory = new GlassButton("恢复默认");
    QFutureWatcher<QStringList> availability;
    bool checkingFiles = false;
    bool recheckFiles = false;
    QLabel *feedback = new QLabel;
    bool refreshing = false;

public:
    explicit SettingsWindow(Controller &c) : controller(c) {
        setWindowTitle("Codex 与 Antigravity 动画");
        setAttribute(Qt::WA_DeleteOnClose);
        setMinimumWidth(572);
        setThemePalette(controller.themePalette());
        surface = new GlassPane(this, GlassStyle::Crystal);
        shellLayout = new QVBoxLayout(surface);
#ifdef Q_OS_MACOS
        shellLayout->setContentsMargins(22, 8, 22, 18);
#else
        shellLayout->setContentsMargins(22, 16, 22, 18);
#endif
        shellLayout->setSpacing(14);
        headerLayout = new QHBoxLayout;
        headerLayout->setContentsMargins(3, 0, 0, 0);
        headerLayout->setSpacing(10);
        auto *title = new QLabel("动画设置");
        title->setObjectName("title");
        headerLayout->addWidget(title, 1);
        auto *steam = new GlassButton("Steam 创意工坊", QIcon::ThemeIcon::InsertLink);
        auto *gallery = new GlassButton("壁纸库", QIcon::ThemeIcon::InsertImage);
        steam->setToolTip("从 Steam 创意工坊下载视频");
        gallery->setToolTip("浏览、预览并分配已保存的视频");
        surface->addGlass(steam);
        surface->addGlass(gallery);
        headerLayout->addWidget(steam);
        headerLayout->addWidget(gallery);
        shellLayout->addLayout(headerLayout);
        selectorBar = new ScopeBar(scope, surface, 0);
        selectorBar->setAccessibleName("设置应用");
        surface->addGlass(selectorBar);
        shellLayout->addWidget(selectorBar);

        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setAutoFillBackground(false);
        scroll->viewport()->setAutoFillBackground(false);
        shellLayout->addWidget(scroll, 1);
        auto *pane = new QWidget;
        rowsLayout = new QVBoxLayout(pane);
        rowsLayout->setContentsMargins(0, 0, 0, 2);
        rowsLayout->setSpacing(14);
        rowsLayout->setAlignment(Qt::AlignTop);
        options->setObjectName("card");
        auto *form = new QFormLayout(options);
        form->setContentsMargins(18, 14, 18, 14);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->setHorizontalSpacing(18);
        form->setVerticalSpacing(9);
        auto *startup = new QHBoxLayout;
        startup->setSpacing(18);
        startup->addWidget(intro, 1);
        auto *separator = new QFrame;
        separator->setObjectName("rule");
        separator->setFixedWidth(1);
        startup->addWidget(separator);
        startup->addWidget(loop, 1);
        form->addRow(startup);
        auto *divider = new QFrame;
        divider->setObjectName("rule");
        divider->setFixedHeight(1);
        form->addRow(divider);
        auto *behavior = new ScopeBar(inactive, options, 0, {"继续播放", "暂停留帧", "暂停并隐藏"});
        behavior->setAccessibleName("循环背景失焦时");
        form->addRow("循环背景失焦时", behavior);
        addSlider(form, "背景不透明度", opacity, 80, opacityText);
        addSlider(form, "开屏音量", volume, 100, volumeText);
        rowsLayout->addWidget(options);

        libraryCard->setObjectName("card");
        libraryCard->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        auto *storage = new QVBoxLayout(libraryCard);
        storage->setContentsMargins(18, 12, 18, 12);
        storage->setSpacing(5);
        auto *directoryRow = new QHBoxLayout;
        directoryRow->setSpacing(8);
        directoryLabel->setObjectName("heading");
        directoryRow->addWidget(directoryLabel, 1);
        auto *chooseDirectory = new GlassButton("更改目录", QIcon::ThemeIcon::FolderOpen);
        defaultDirectory->setObjectName("quiet");
        defaultDirectory->setAccessibleName("恢复默认视频目录");
        defaultDirectory->setToolTip(QDir::toNativeSeparators(defaultVideoDirectory()));
        directoryRow->addWidget(chooseDirectory);
        directoryRow->addWidget(defaultDirectory);
        storage->addLayout(directoryRow);
        directoryPath->setReadOnly(true);
        directoryPath->setFrameShape(QFrame::NoFrame);
        directoryPath->setAttribute(Qt::WA_MacShowFocusRect, false);
        directoryPath->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        directoryPath->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        directoryPath->document()->setDocumentMargin(0);
        directoryPath->setAccessibleName("视频保存目录");
        directoryPath->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        directoryPath->setTabChangesFocus(true);
        storage->addWidget(directoryPath);
        rowsLayout->addWidget(libraryCard);

        appearanceCard->setObjectName("card");
        appearanceCard->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
        auto *appearanceRow = new QHBoxLayout(appearanceCard);
        appearanceRow->setContentsMargins(18, 12, 18, 12);
        appearanceRow->setSpacing(14);
        auto *paletteLabel = new QLabel("界面配色");
        paletteLabel->setObjectName("heading");
        appearanceRow->addWidget(paletteLabel);
        auto *paletteBar = new ScopeBar(paletteGroup, appearanceCard,
                                        static_cast<int>(controller.themePalette()),
                                        {"清岚青蓝", "原生星蓝", "极简银灰"});
        paletteBar->setAccessibleName("界面配色");
        appearanceRow->addWidget(paletteBar, 1);
        rowsLayout->addWidget(appearanceCard);

        videoCard->setObjectName("card");
        auto *sourceRows = new QVBoxLayout(videoCard);
        sourceRows->setContentsMargins(18, 14, 18, 14);
        sourceRows->setSpacing(11);
        for (auto *row : {&introRow, &loopRow}) {
            if (row == &loopRow) {
                auto *rule = new QFrame;
                rule->setObjectName("rule");
                rule->setFixedHeight(1);
                sourceRows->addWidget(rule);
            }
            auto *line = new QHBoxLayout;
            line->setSpacing(8);
            auto *description = new QVBoxLayout;
            description->setSpacing(3);
            auto *heading = new QLabel(row->title);
            heading->setObjectName("heading");
            description->addWidget(heading);
            row->status->setObjectName("secondary");
            row->status->setAccessibleName(row->title);
            description->addWidget(row->status);
            line->addLayout(description, 1);
            auto *local = new GlassButton("选择 MP4", QIcon::ThemeIcon::CameraVideo);
            heading->setBuddy(local);
            row->clear->setObjectName("quiet");
            local->setAccessibleName("选择" + row->title + " MP4");
            row->clear->setAccessibleName("清除" + row->title);
            row->clear->setToolTip("仅清除所选应用的" + row->title + "设置，保留原文件。");
            line->addWidget(local);
            line->addWidget(row->clear);
            sourceRows->addLayout(line);
            connect(local, &QPushButton::clicked, this, [this, row] { choose(row); });
            connect(row->clear, &QPushButton::clicked, this, [this, row] {
                setVideo(selectedApps(scope.checkedId()), row, {});
            });
        }
        rowsLayout->insertWidget(0, videoCard);
        scroll->setWidget(pane);
        pane->setAutoFillBackground(false);
        feedback->setWordWrap(true);
        feedback->setTextFormat(Qt::PlainText);
        feedback->setObjectName("secondary");
        feedback->setAlignment(Qt::AlignCenter);
        shellLayout->addWidget(feedback);
        actionsLayout = new QHBoxLayout;
        actionsLayout->setSpacing(10);
        auto *play = new GlassButton("开启循环背景", QIcon::ThemeIcon::MediaPlaylistRepeat);
        auto *opening = new GlassButton("播放一次开屏", QIcon::ThemeIcon::MediaPlaybackStart);
        auto *stop = new GlassButton("关闭动画", QIcon::ThemeIcon::MediaPlaybackStop);
        play->setObjectName("primary");
        for (auto *button : {opening, play, stop}) {
            actionsLayout->addWidget(button, 1);
            surface->addGlass(button);
        }
        shellLayout->addLayout(actionsLayout);
        connect(&scope, &QButtonGroup::idToggled, this, [this](int, bool checked) {
            if (checked) refresh();
        });
        connect(&paletteGroup, &QButtonGroup::idClicked, this, [this](int id) {
            if (refreshing || id < 0 || id > 2) return;
            const auto selected = static_cast<ThemePalette>(id);
            if (!controller.setThemePalette(selected)) {
                setThemePalette(controller.themePalette());
                refresh("无法保存配色设置。");
                return;
            }
            setThemePalette(selected);
            showFeedback({});
        });
        connect(intro, &QCheckBox::clicked, this, [this] { commit(); });
        connect(loop, &QCheckBox::clicked, this, [this] { commit(); });
        connect(&inactive, &QButtonGroup::idClicked, this, [this] { commit(); });
        connect(play, &QPushButton::clicked, this, [this] { preview(false); });
        connect(opening, &QPushButton::clicked, this, [this] { preview(true); });
        connect(stop, &QPushButton::clicked, this, [this] {
            controller.stop(selectedApps(scope.checkedId()));
            showFeedback({});
        });
        connect(chooseDirectory, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getExistingDirectory(this, "选择视频保存目录", controller.videoDirectory());
            if (!path.isEmpty()) changeDirectory(path);
        });
        connect(defaultDirectory, &QPushButton::clicked, this, [this] {
            changeDirectory(defaultVideoDirectory());
        });
        connect(steam, &QPushButton::clicked, this, [this] {
            openWorkshop(this, dataDirectory(), controller.videoDirectory(),
                         [this, targets = selectedApps(scope.checkedId())](const QString &path) {
                return setVideo(targets, &loopRow, path);
            });
        });
        connect(gallery, &QPushButton::clicked, this, [this] {
            showFeedback({});
            showGallery();
        });
        connect(&availability, &QFutureWatcher<QStringList>::finished, this, [this] {
            checkingFiles = false;
            if (recheckFiles) refreshVideos();
            else showVideos(availability.result());
        });
        const auto folder = controller.videoDirectory();
        if (folder == defaultVideoDirectory() && prepareVideoDirectory(folder).isEmpty())
            refresh("无法访问默认视频目录，请更改目录或检查权限。");
        else refresh();
    }

protected:
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        if (auto *handle = windowHandle())
            connect(handle, &QWindow::screenChanged, this, &SettingsWindow::watchScreen, Qt::UniqueConnection);
        watchScreen(screen());
    }

    void changeEvent(QEvent *event) override {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::ActivationChange && isActiveWindow()) refreshVideos();
    }

private:
    void watchScreen(QScreen *display) {
        disconnect(workAreaChanged);
        disconnect(scaleChanged);
        if (!display) return;
        workAreaChanged = connect(display, &QScreen::availableGeometryChanged, this, &SettingsWindow::fitContent);
        scaleChanged = connect(display, &QScreen::logicalDotsPerInchChanged, this, &SettingsWindow::fitContent);
        fitContent();
    }

    void fitContent() {
        auto *pane = scroll->widget();
        if (!pane || !screen()) return;
        surface->ensurePolished();
        for (auto *card : {videoCard, options, libraryCard, appearanceCard}) card->ensurePolished();
        directoryPath->setFixedHeight(directoryPath->fontMetrics().lineSpacing() * 2 + 8);
        rowsLayout->activate();
        shellLayout->activate();
        const auto available = screen()->availableGeometry();
        const int frame = qMax(0, frameGeometry().height() - height());
        const auto margins = shellLayout->contentsMargins();
        const int inset = margins.left() + margins.right();
        const int contentWidth = isVisible() ? width() : qMin(available.width(), qMax(620, pane->sizeHint().width() + inset));
        const int cardWidth = qMax(1, contentWidth - inset);
        const auto cardHeight = [cardWidth](const QWidget *card) {
            const int hint = card->hasHeightForWidth() ? card->heightForWidth(cardWidth) : card->sizeHint().height();
            return qMax(hint, card->minimumSizeHint().height());
        };
        // Always reserve the full 4-card height so switching tabs never resizes the window or clips cards.
        const auto rowsMargins = rowsLayout->contentsMargins();
        const int cardsHeight = cardHeight(videoCard) + cardHeight(options)
            + cardHeight(libraryCard) + cardHeight(appearanceCard)
            + rowsLayout->spacing() * 3 + rowsMargins.top() + rowsMargins.bottom();
        const int maxBodyHeight = qMax(cardsHeight, pane->sizeHint().height());
        const int feedbackReserve = feedback->fontMetrics().lineSpacing() + 18;
        const int chromeHeight = margins.top() + margins.bottom()
            + headerLayout->sizeHint().height()
            + selectorBar->sizeHint().height()
            + actionsLayout->sizeHint().height()
            + shellLayout->spacing() * 3
            + feedbackReserve;
        const int desired = chromeHeight + maxBodyHeight;
        resize(contentWidth, qMin(desired, qMax(1, available.height() - frame - 16)));
        if (isVisible()) {
            const auto outer = frameGeometry();
            const int top = qMax(available.top(), qMin(outer.top(), available.bottom() - outer.height() + 1));
            if (top != outer.top()) move(outer.left(), top);
        }
    }

    void showFeedback(const QString &message) {
        if (!refreshing && message == feedback->text()) return;
        feedback->setText(message);
        feedback->setVisible(!message.isEmpty());
    }

    void addSlider(QFormLayout *form, const QString &label, QSlider *slider, int max, QLabel *text) {
        auto *row = new QHBoxLayout;
        slider->setRange(0, max);
        slider->setAccessibleName(label);
        slider->setAttribute(Qt::WA_MacShowFocusRect, false);
        text->setMinimumWidth(48);
        text->setObjectName("percentage");
        text->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        row->addWidget(slider);
        row->addWidget(text);
        form->addRow(label, row);
        connect(slider, &QSlider::valueChanged, this, [this, slider, text](int value) {
            text->setText(QString::number(value) + "%");
            if (refreshing || scope.checkedId() == 2) return;
            if (slider->isSliderDown()) {
                const auto app = selectedApps(scope.checkedId()).first();
                auto p = controller.profiles()[index(app)];
                if (slider == volume) p.volume = value / 100.;
                else p.opacity = value / 100.;
                controller.adjust(app, p);
            } else commit(slider);
        });
        connect(slider, &QSlider::sliderReleased, this, [this, slider] { commit(slider); });
    }

    void showGallery() {
        auto *dialog = openGallery(this, controller, scope.checkedId());
        // A sheet may close without reactivating the parent. Even Cancel can
        // follow a confirmed removal, so always read the saved profiles again.
        connect(dialog, &QDialog::finished, this, &SettingsWindow::refreshVideos);
    }

    void changeDirectory(const QString &path) {
        setEnabled(false);
        showFeedback("正在检查目录…");
        auto *check = new QFutureWatcher<QString>(this);
        connect(check, &QFutureWatcher<QString>::finished, this, [this, check] {
            const auto folder = check->result();
            check->deleteLater();
            setEnabled(true);
            if (folder.isEmpty()) {
                showFeedback("目录不可用，请选择可读写的文件夹。");
                return;
            }
            if (!controller.setVideoDirectory(folder)) {
                showFeedback("无法保存目录设置，仍使用原目录。");
                return;
            }
            refresh("已更新视频保存目录，原文件保留在原处。");
            showGallery();
        });
        check->setFuture(QtConcurrent::run([path] {
            const auto folder = prepareVideoDirectory(path);
            if (folder.isEmpty()) return QString();
            // Check effective write access, including Windows ACLs and read-only mounts.
            QTemporaryFile probe(QDir(folder).filePath(".workshop-check-XXXXXX"));
            if (!probe.open()) return QString();
            return path == defaultVideoDirectory() ? path : folder;
        }));
    }

    void showVideos(const QStringList &missing) {
        const auto targets = selectedApps(scope.checkedId());
        for (auto *row : {&introRow, &loopRow}) {
            QStringList lines, details;
            bool configured = false;
            for (App app : targets) {
                const auto &path = controller.profiles()[index(app)].videoPath(row->role);
                QString prefix = targets.size() > 1 ? name(app) + " · " : QString();
                if (path.isEmpty()) {
                    lines << prefix + "未设置";
                    details << lines.last();
                    continue;
                }
                configured = true;
                if (missing.contains(path)) prefix += "文件不可用 · ";
                lines << prefix + QFileInfo(path).fileName();
                details << prefix + QDir::toNativeSeparators(path);
            }
            row->status->setVideoText(lines.join('\n'));
            row->status->setToolTip(details.join('\n'));
            row->status->setAccessibleDescription(row->status->toolTip());
            row->clear->setEnabled(configured);
        }
    }

    void refreshVideos() {
        showVideos({});
        // A previous library may be on a disconnected volume. Keep one check in
        // flight and discard it if the selection changes while waiting.
        recheckFiles = checkingFiles;
        if (checkingFiles) return;
        QStringList paths;
        for (auto app : selectedApps(scope.checkedId())) {
            for (const auto *row : {&introRow, &loopRow}) {
                const auto &path = controller.profiles()[index(app)].videoPath(row->role);
                if (!path.isEmpty() && !paths.contains(path)) paths.append(path);
            }
        }
        if (paths.isEmpty()) return;
        checkingFiles = true;
        availability.setFuture(QtConcurrent::run([paths] {
            QStringList missing;
            for (const auto &path : paths) {
                const QFileInfo file(path);
                if (!file.isFile() || !file.isReadable()) missing.append(path);
            }
            return missing;
        }));
    }

    void refresh(const QString &message = {}) {
        refreshing = true;
        const int i = scope.checkedId();
        options->setVisible(i != 2);
        if (i == 0 || i == 1) {
            const auto &p = controller.profiles()[i];
            intro->setChecked(p.playIntro);
            loop->setChecked(p.loopBackground);
            if (auto *option = inactive.button(static_cast<int>(p.inactive))) option->setChecked(true);
            opacity->setValue(qRound(p.opacity * 100));
            volume->setValue(qRound(p.volume * 100));
            opacityText->setText(QString::number(opacity->value()) + "%");
            volumeText->setText(QString::number(volume->value()) + "%");
        }
        refreshVideos();
        const auto folder = controller.videoDirectory();
        const bool custom = folder != defaultVideoDirectory();
        directoryLabel->setText(custom ? "视频保存目录" : "视频保存目录 · 默认");
        const auto path = QDir::toNativeSeparators(folder);
        directoryPath->setPlainText(path);
        directoryPath->setToolTip(path);
        defaultDirectory->setEnabled(custom);
        if (auto *option = paletteGroup.button(static_cast<int>(controller.themePalette())))
            option->setChecked(true);
        showFeedback(message);
        refreshing = false;
    }

    void commit(QSlider *slider = nullptr) {
        const int i = scope.checkedId();
        if (refreshing || i < 0 || i > 1) return;
        auto proposed = controller.profiles();
        auto &p = proposed[i];
        p.playIntro = intro->isChecked();
        p.loopBackground = loop->isChecked();
        p.inactive = static_cast<Inactive>(inactive.checkedId());
        if (slider == opacity) p.opacity = opacity->value() / 100.;
        if (slider == volume) p.volume = volume->value() / 100.;
        if (!controller.save(proposed)) {
            controller.adjust(apps[i], controller.profiles()[i]);
            refresh("无法保存设置。");
        } else showFeedback({});
    }

    void preview(bool withIntro) {
        showFeedback(controller.preview(selectedApps(scope.checkedId()), withIntro));
    }

    bool setVideo(const Selection &targets, const VideoRow *row, const QString &path) {
        const bool ok = controller.applyVideo(targets, row->role, path);
        const QString action = path.isEmpty() ? "已清除" : "已设置";
        refresh(ok ? action + row->title + "。" : QString("无法保存设置。"));
        return ok;
    }

    void choose(const VideoRow *row) {
        const auto targets = selectedApps(scope.checkedId());
        const auto path = QFileDialog::getOpenFileName(this, "选择" + row->title, {}, "MP4 (*.mp4 *.MP4)");
        if (path.isEmpty()) return;
        setEnabled(false);
        showFeedback("正在检查 MP4…");
        auto *check = new QFutureWatcher<bool>(this);
        connect(check, &QFutureWatcher<bool>::finished, this, [this, check, targets, row, path] {
            setEnabled(true);
            if (check->result()) setVideo(targets, row, path);
            else showFeedback("请选择包含画面且可以播放的 MP4。");
            check->deleteLater();
        });
        check->setFuture(QtConcurrent::run([path] {
            return path.endsWith(".mp4", Qt::CaseInsensitive) && !poster(path, QSize(128, 72)).isNull();
        }));
    }
};
} // namespace

QWidget *createSettingsWindow(Controller &controller) {
    return new SettingsWindow(controller);
}
} // namespace boot
