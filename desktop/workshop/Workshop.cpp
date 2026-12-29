// SPDX-License-Identifier: GPL-3.0-only
#include "Workshop.h"
#include "Session.h"
#include "Video.h"
#include "../GlassPane.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPixmap>
#include <QPointer>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRandomGenerator>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <memory>
#include <type_traits>
#include <utility>

namespace boot {
namespace {
using namespace workshop;
using Apply = std::function<bool(const QString &)>;

constexpr int wallpaperEngine = 431960;
constexpr int maxMessage = 2 * 1024 * 1024;
const QString loginFailed = QStringLiteral("Steam 登录失败，请检查账号与验证码，或改用扫码登录。");
const QString unavailable = QStringLiteral("Steam 无法读取该作品，请检查链接和网络。");
const QString helperMissing = QStringLiteral("找不到 Steam 下载组件或无法启动，请重新安装应用。");

QString itemId(const QString &input) {
    const QUrl url(input.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || !url.userInfo().isEmpty() || url.port() != -1)
        return {};
    const auto path = url.path().toLower().split('/', Qt::SkipEmptyParts);
    QString value;
    if (url.host() == "steamcommunity.com" && (url.scheme() == "https" || url.scheme() == "http")
        && path.size() == 2 && (path[0] == "sharedfiles" || path[0] == "workshop")
        && path[1] == "filedetails") {
        const auto ids = QUrlQuery(url).allQueryItemValues("id");
        if (ids.size() != 1)
            return {};
        value = ids.front();
    } else if (url.scheme() == "steam" && url.host() == "url" && path.size() == 2
               && path[0] == "communityfilepage") {
        value = path[1];
    }
    for (QChar ch : value) {
        if (ch < '0' || ch > '9')
            return {};
    }
    const auto id = value.toULongLong();
    return id > 0 ? QString::number(id) : QString();
}

QString helperPath() {
#if defined(Q_PROCESSOR_ARM_64)
    const QString name = "SteamWorkshop-arm64";
#else
    const QString name = "SteamWorkshop-x64";
#endif
    const auto bin = QCoreApplication::applicationDirPath();
#ifdef Q_OS_MACOS
    return QDir::cleanPath(bin + "/../Helpers/" + name);
#else
    return bin + '/' + name + ".exe";
#endif
}

bool singleLine(const QString &value) {
    return !value.isEmpty() && !value.contains('\n') && !value.contains('\r') && !value.contains(QChar::Null);
}

class WorkshopDialog final : public QDialog {
    enum Mode { Saved, QR, Credentials };
    const QString dataDir;
    const QString videoDir;
    const Apply apply;
    QNetworkAccessManager network;
    QPointer<QNetworkReply> reply;
    QProcess *process = nullptr;
    std::shared_ptr<DownloadJob> job;
    const std::shared_ptr<std::atomic_bool> cancelled = std::make_shared<std::atomic_bool>(false);
    Session saved, incoming;
    QString id;
    QByteArray password;
    bool busy = false;
    bool canForget = false;

    QLineEdit *link = new QLineEdit;
    QButtonGroup mode{this};
    ScopeBar *loginMethods = nullptr;
    QLineEdit *account = new QLineEdit;
    QLineEdit *secret = new QLineEdit;
    QLineEdit *code = new QLineEdit;
    QLabel *message = new QLabel;
    QLabel *qr = new QLabel;
    QProgressBar *progress = new QProgressBar;
    QPushButton *paste = new GlassButton("粘贴链接", QIcon::ThemeIcon::EditPaste);
    QPushButton *approve = new GlassButton("在手机上确认");
    QPushButton *useCode = new GlassButton("改用验证码");
    QPushButton *submit = new GlassButton("提交验证码");
    QPushButton *forget = new GlassButton("清除登录");
    QCheckBox *applyAfterDownload = new GlassSwitch("导入后设为当前所选应用的背景");
    QPushButton *start = new GlassButton("下载到壁纸库");
    QPushButton *cancel = new GlassButton("取消");

public:
    WorkshopDialog(QWidget *parent, QString dir, QString videos, Apply callback)
        : QDialog(parent), dataDir(std::move(dir)), videoDir(std::move(videos)), apply(std::move(callback)) {
        setWindowTitle("从 Steam 创意工坊导入");
        setAttribute(Qt::WA_DeleteOnClose);
        auto *surface = new GlassPane(this, GlassStyle::Crystal);
        this->layout()->setSizeConstraint(QLayout::SetFixedSize);
        surface->setMinimumWidth(536);
        auto *layout = new QVBoxLayout(surface);
        layout->setContentsMargins(22, 18, 22, 18);
        layout->setSpacing(13);
        auto *heading = new QLabel("Steam 创意工坊");
        heading->setObjectName("title");
        layout->addWidget(heading);
        auto section = [layout](const QString &title, QWidget *action = nullptr) {
            auto *card = new QFrame;
            card->setObjectName("card");
            auto *body = new QVBoxLayout(card);
            body->setContentsMargins(16, 13, 16, 14);
            body->setSpacing(10);
            auto *header = new QHBoxLayout;
            auto *caption = new QLabel(title);
            caption->setObjectName("heading");
            header->addWidget(caption, 1);
            if (action) header->addWidget(action);
            body->addLayout(header);
            layout->addWidget(card);
            return body;
        };
        auto *source = section("作品链接");
        auto *address = new QHBoxLayout;
        link->setPlaceholderText("粘贴 Wallpaper Engine 视频作品链接");
        link->setClearButtonEnabled(true);
        address->addWidget(link, 1);
        address->addWidget(paste);
        source->addLayout(address);
        source->addWidget(applyAfterDownload);

        forget->setObjectName("danger");
        forget->setAccessibleName("清除本机保存的 Steam 登录");
        auto *login = section("Steam 登录", forget);
        loginMethods = new ScopeBar(mode, surface, QR, {"已保存的登录", "手机扫码", "账号密码"});
        loginMethods->setAccessibleName("Steam 登录方式");
        mode.button(Saved)->hide();
        login->addWidget(loginMethods);
        account->setPlaceholderText("Steam 账号名");
        account->setClearButtonEnabled(true);
        secret->setPlaceholderText("Steam 密码");
        code->setPlaceholderText("Steam Guard 验证码");
        for (auto input : {link, account, secret, code})
            input->setAccessibleName(input->placeholderText());
        for (auto input : {secret, code})
            input->setEchoMode(QLineEdit::Password);
        message->setWordWrap(true);
        message->setTextFormat(Qt::PlainText);
        message->setObjectName("secondary");
        qr->setAlignment(Qt::AlignCenter);
        qr->setAccessibleName("Steam 登录二维码");
        progress->setRange(0, 0);
        progress->setTextVisible(false);
        auto *credentials = new QHBoxLayout;
        credentials->addWidget(account, 1);
        credentials->addWidget(secret, 1);
        login->addLayout(credentials);
        login->addWidget(message);
        login->addWidget(progress);
        login->addWidget(qr);
        auto *verification = new QHBoxLayout;
        verification->addWidget(approve);
        verification->addWidget(useCode);
        verification->addWidget(code, 1);
        verification->addWidget(submit);
        login->addLayout(verification);
        auto *actions = new QHBoxLayout;
        actions->setSpacing(10);
        start->setObjectName("primary");
        cancel->setMinimumWidth(80);
        actions->addStretch();
        actions->addWidget(cancel);
        actions->addWidget(start);
        layout->addLayout(actions);
        surface->addGlass(loginMethods);
        for (auto *button : {paste, approve, useCode, submit, cancel, start}) surface->addGlass(button);
        connect(paste, &QPushButton::clicked, this, [this] { link->setText(QApplication::clipboard()->text()); });
        connect(&mode, &QButtonGroup::idToggled, this, [this](int, bool on) {
            if (!on) return;
            secret->clear();
            refresh();
        });
        connect(applyAfterDownload, &QCheckBox::toggled, this, [this](bool checked) {
            start->setText(checked ? "导入并设为背景" : "下载到壁纸库");
        });
        connect(start, &QPushButton::clicked, this, &WorkshopDialog::begin);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(forget, &QPushButton::clicked, this, [this] { clearLogin(false); });
        connect(approve, &QPushButton::clicked, this, [this] {
            respond("approve", "请在 Steam 手机 App 确认登录。");
        });
        connect(useCode, &QPushButton::clicked, this, [this] {
            respond("code", "正在切换到验证码登录…");
        });
        auto submitCode = [this] {
            if (code->isVisible() && singleLine(code->text().trimmed()))
                respond(code->text().trimmed().toUtf8(), "正在验证 Steam Guard 验证码…");
        };
        connect(code, &QLineEdit::returnPressed, this, submitCode);
        connect(submit, &QPushButton::clicked, this, submitCode);

        busy = true;
        hidePrompt();
        refresh();
        message->setText("正在读取已保存的登录…");
        background([dir = dataDir] {
            Session session;
            const bool ok = loadSession(dir, session);
            return std::make_pair(ok, session);
        }, [this](auto result) {
            saved = result.second;
            canForget = !result.first || !saved.account.isEmpty();
            updateModes();
            finish(result.first ? "支持 Wallpaper Engine 的视频壁纸作品链接。" : "无法读取已保存的登录，可重新登录。");
            link->setFocus();
        });
    }

    ~WorkshopDialog() override { stop(); }

private:
    template<typename Work, typename Done>
    void background(Work work, Done callback) {
        using Result = std::invoke_result_t<Work>;
        auto watcher = new QFutureWatcher<Result>(this);
        connect(watcher, &QFutureWatcher<Result>::finished, this, [this, watcher, callback] {
            watcher->deleteLater();
            if (!cancelled->load())
                callback(watcher->result());
        });
        watcher->setFuture(QtConcurrent::run(std::move(work)));
    }

    void done(int result) override {
        stop();
        QDialog::done(result);
    }

    void stop() {
        if (cancelled->exchange(true))
            return;
        if (reply) {
            reply->disconnect(this);
            reply->abort();
        }
        releaseProcess();
        password.fill(0);
        secret->clear();
        hidePrompt();
    }

    void releaseProcess() {
        if (auto child = std::exchange(process, nullptr)) {
            child->disconnect(this);
            if (child->state() != QProcess::NotRunning) {
                // Let the OS finish closing files before the temporary directory goes away.
                child->setParent(qApp);
                connect(child, &QProcess::finished, child, [child, keep = job] { child->deleteLater(); });
                connect(child, &QProcess::errorOccurred, child, [child](QProcess::ProcessError error) {
                    if (error == QProcess::FailedToStart)
                        child->deleteLater();
                });
                connect(child, &QProcess::started, child, &QProcess::kill);
                child->kill();
            } else {
                child->deleteLater();
            }
        }
        job.reset();
    }

    void updateModes() {
        const bool available = !saved.account.isEmpty();
        mode.button(Saved)->setVisible(available);
        mode.button(Saved)->setEnabled(available);
        mode.button(available ? Saved : QR)->setChecked(true);
    }

    void refresh() {
        const bool credentials = !busy && mode.checkedId() == Credentials;
        account->setVisible(credentials);
        secret->setVisible(credentials);
        link->setEnabled(!busy);
        loginMethods->setEnabled(!busy);
        paste->setEnabled(!busy);
        applyAfterDownload->setEnabled(!busy);
        forget->setVisible(canForget);
        forget->setEnabled(!busy);
        start->setEnabled(!busy);
        start->setDefault(!busy);
        progress->setVisible(busy);
    }

    void hidePrompt() {
        qr->clear();
        qr->hide();
        approve->hide();
        useCode->hide();
        code->clear();
        code->hide();
        submit->hide();
    }

    void finish(const QString &text) {
        releaseProcess();
        password.fill(0);
        password.clear();
        incoming = {};
        busy = false;
        hidePrompt();
        message->setText(text);
        refresh();
    }

    void clearLogin(bool expired) {
        releaseProcess();
        busy = true;
        hidePrompt();
        refresh();
        message->setText("正在清除 Steam 登录…");
        background([dir = dataDir] { return clearSession(dir); }, [this, expired](bool ok) {
            canForget = !ok;
            if (ok || expired) {
                saved = {};
                updateModes();
            }
            if (!ok)
                finish("未能清除系统中保存的 Steam 登录。");
            else
                finish(expired ? "登录已过期，请重新登录。" : "已清除本机保存的 Steam 登录。");
        });
    }

    void begin() {
        if (busy)
            return;
        id = itemId(link->text());
        if (id.isEmpty()) {
            message->setText("请输入有效的 Steam 创意工坊作品链接。");
            return;
        }
        if (mode.checkedId() == Credentials) {
            if (!validAccount(account->text().trimmed()) || !singleLine(secret->text())) {
                message->setText("请输入 Steam 账号名和密码。");
                return;
            }
            password = secret->text().toUtf8();
        }
        secret->clear();
        cancel->setText("取消");
        busy = true;
        refresh();
        message->setText("正在读取创意工坊作品…");
        QNetworkRequest request(QUrl("https://api.steampowered.com/ISteamRemoteStorage/GetPublishedFileDetails/v1/"));
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(25000);
        reply = network.post(request, "itemcount=1&publishedfileids%5B0%5D=" + id.toLatin1());
        connect(reply, &QNetworkReply::readyRead, this, [this] {
            if (reply && reply->bytesAvailable() > maxMessage)
                reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, &WorkshopDialog::details);
    }

    void details() {
        auto response = reply.data();
        reply.clear();
        response->deleteLater();
        if (response->error() != QNetworkReply::NoError ||
            response->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200 ||
            response->bytesAvailable() > maxMessage)
            return finish(unavailable);
        const auto data = QJsonDocument::fromJson(response->readAll()).object();
        const auto items = data.value("response").toObject().value("publishedfiledetails").toArray();
        if (items.isEmpty())
            return finish(unavailable);
        const auto item = items.first().toObject();
        if (item.value("result").toInt() != 1 || item.value("publishedfileid").toString() != id)
            return finish(unavailable);
        if (item.value("consumer_app_id").toInt() != wallpaperEngine)
            return finish("该作品不属于 Wallpaper Engine。");
        bool video = false;
        for (const auto &tag : item.value("tags").toArray()) {
            if (tag.toObject().value("tag").toString().toLower() == "video") {
                video = true;
                break;
            }
        }
        if (!video)
            return finish("请选择 Wallpaper Engine 中类型为「视频」的壁纸。");
        const auto updated = item.value("time_updated").toInteger();
        if (updated < 0)
            return finish(unavailable);
        job = std::make_shared<DownloadJob>(videoDir, id + '-' + QString::number(updated));
        background([task = job, stop = cancelled] { return task->prepare(*stop); },
                   [this](const Video &cached) {
            if (!cached.error.isEmpty())
                finish(cached.error);
            else if (!cached.path.isEmpty())
                complete(cached.path, true);
            else
                download();
        });
    }

    void download() {
        if (!QFileInfo(helperPath()).isExecutable())
            return finish(helperMissing);
        const auto &temporary = job->temporaryDirectory();
        message->setText("正在连接 Steam…");
        const auto login = mode.checkedId();
        const auto loginId = QRandomGenerator::system()->bounded(1u, 0xffffffffu);
        QStringList args{"-app", QString::number(wallpaperEngine), "-pubfile", id,
                         "-dir", temporary.filePath("video"), "-remember-password", "-loginid", QString::number(loginId)};
        if (login == QR)
            args << "-qr";
        process = new QProcess(this);
        process->setWorkingDirectory(temporary.path());
        process->setStandardErrorFile(QProcess::nullDevice());
        connect(process, &QProcess::started, this, [this, login] {
            QByteArray initial;
            if (login == Saved)
                initial = saved.account.toUtf8() + '\n' + saved.configuration;
            else if (login == Credentials)
                initial = account->text().trimmed().toUtf8() + '\n';
            else
                initial = "\n";
            if (process->write(initial + '\n') < 0)
                finish(loginFailed);
        });
        connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
                finish("无法启动 Steam 下载组件，请检查组件和视频保存目录。");
            else if (error == QProcess::WriteError || error == QProcess::ReadError)
                finish("无法与 Steam 下载组件通信，请重试。");
        });
        connect(process, &QProcess::readyReadStandardOutput, this, &WorkshopDialog::readOutput);
        connect(process, &QProcess::finished, this, &WorkshopDialog::downloaded);
        process->start(helperPath(), args);
    }

    void respond(const QByteArray &line, const QString &status) {
        if (!process || process->state() != QProcess::Running || process->write(line + '\n') < 0)
            return finish(loginFailed);
        hidePrompt();
        message->setText(status);
    }

    void readOutput() {
        while (process && process->canReadLine()) {
            const auto line = process->readLine(maxMessage + 1);
            if (!line.endsWith('\n'))
                return finish(loginFailed);
            const auto parts = line.trimmed().split(' ');
            const auto event = parts.value(0);
            const auto value = parts.value(1);
            if ((event == "WORKSHOP_SESSION_EXPIRED" || event == "WORKSHOP_PASSWORD")
                && mode.checkedId() == Saved)
                return clearLogin(true);
            if (event == "WORKSHOP_AUTH_FAILED" || event == "WORKSHOP_SESSION_EXPIRED")
                return finish(loginFailed);
            if (event == "WORKSHOP_NO_LICENSE")
                return finish("此账号无法访问 Wallpaper Engine，请使用已购买它的 Steam 账号。");
            if (event == "WORKSHOP_SESSION") {
                incoming.configuration = value;
                continue;
            }
            if (!incoming.account.isEmpty())
                continue;
            hidePrompt();
            if (event == "WORKSHOP_PASSWORD") {
                if (password.isEmpty())
                    return finish(loginFailed);
                respond(password, "正在登录 Steam…");
                password.fill(0);
                password.clear();
            } else if (event == "WORKSHOP_QR") {
                QPixmap image;
                if (!image.loadFromData(QByteArray::fromBase64(value), "PNG"))
                    return finish(loginFailed);
                qr->setPixmap(image);
                qr->show();
                message->setText("请用 Steam 手机 App 扫码并确认登录。");
            } else if (event == "WORKSHOP_APPROVAL") {
                approve->show();
                useCode->show();
                message->setText("Steam Guard 需要你确认登录。");
            } else if (event == "WORKSHOP_CODE") {
                message->setText(parts.value(2) == "retry" ? "验证码有误，请重新输入。" :
                                 value == "email" ? "请输入邮件中的 Steam Guard 验证码。" :
                                                    "请输入 Steam 手机 App 中的验证码。");
                code->show();
                submit->show();
                code->setFocus();
            } else if (event == "WORKSHOP_SIGNED_IN") {
                incoming.account = QString::fromUtf8(value);
                if (parts.size() != 2 || !validAccount(incoming.account))
                    return finish(loginFailed);
                message->setText("已登录，正在从 Steam 下载 MP4…");
            }
        }
        if (process && process->bytesAvailable() > maxMessage)
            finish(loginFailed);
    }

    void downloaded(int exitCode, QProcess::ExitStatus exitStatus) {
        readOutput();
        if (!process)
            return;
        if (exitStatus != QProcess::NormalExit || exitCode != 0)
            return finish("Steam 下载未完成，请检查网络、保存目录和可用空间后重试。");
        if (incoming.account.isEmpty())
            return finish(loginFailed);
        message->setText("正在检查并保存 MP4…");
        const bool reused = mode.checkedId() == Saved && incoming.configuration.isEmpty();
        background([task = job, stop = cancelled] {
            return task->install(*stop);
        }, [this, reused](const Video &result) {
            if (result.path.isEmpty())
                return finish(result.error);
            if (reused)
                return complete(result.path, true);
            background([dir = dataDir, data = incoming, stop = cancelled] {
                return !stop->load() && saveSession(dir, data);
            }, [this, path = result.path](bool ok) {
                if (ok) {
                    saved = incoming;
                    canForget = true;
                    updateModes();
                }
                complete(path, ok);
            });
        });
    }

    void complete(const QString &path, bool savedLogin) {
        if (!applyAfterDownload->isChecked()) {
            cancel->setText("完成");
            return finish(savedLogin ? "视频已保存。请进入壁纸库，选择要使用这段视频的应用。"
                                     : "视频已保存，可在壁纸库中应用。系统未能保存 Steam 登录，下次需要重新登录。");
        }
        QPointer<WorkshopDialog> guard(this);
        const bool applied = apply(path);
        if (!guard)
            return;
        if (!applied)
            return finish("MP4 已下载，但无法保存循环背景设置。");
        if (savedLogin)
            return accept();
        cancel->setText("完成");
        finish("已设为循环背景。系统未能保存 Steam 登录，下次需要重新登录。");
    }
};
}

void openWorkshop(QWidget *parent, const QString &dataDir, const QString &videoDir,
                  std::function<bool(const QString &)> apply) {
    auto dialog = new WorkshopDialog(parent, dataDir, videoDir, std::move(apply));
    dialog->open();
}
}
