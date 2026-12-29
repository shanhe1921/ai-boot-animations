// SPDX-License-Identifier: GPL-3.0-only
#include "Panels.h"
#include "GlassPane.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QMenu>
#include <QMessageBox>
#include <QPointer>
#include <QSaveFile>
#include <QSettings>
#include <QSystemTrayIcon>
#ifdef Q_OS_MACOS
#include <sys/file.h>
#endif

namespace {
const QString title = QStringLiteral("AuraStage");
const QString service = QStringLiteral("io.github.wynneceles.codex-antigravity-boot-animation");
#ifdef Q_OS_MACOS
QString loginPath() {
    return QDir::homePath() + "/Library/LaunchAgents/" + service + ".plist";
}

bool loginEnabled() { return QFileInfo::exists(loginPath()); }

bool setLogin(bool enable) {
    if (!enable) return !loginEnabled() || QFile::remove(loginPath());
    if (!QDir().mkpath(QFileInfo(loginPath()).absolutePath())) return false;
    const auto xml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict><key>Label</key><string>%1</string>"
        "<key>ProgramArguments</key><array><string>%2</string><string>--quiet</string></array>"
        "<key>RunAtLoad</key><true/><key>LimitLoadToSessionType</key><string>Aqua</string>"
        "<key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict></dict></plist>\n")
        .arg(service, QCoreApplication::applicationFilePath().toHtmlEscaped()).toUtf8();
    QSaveFile file(loginPath());
    return file.open(QIODevice::WriteOnly) && file.write(xml) == xml.size() && file.commit();
}
#else
const QString runKey = QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run");
bool loginEnabled() {
    return QSettings(runKey, QSettings::NativeFormat).contains(QCoreApplication::applicationName());
}
bool setLogin(bool enable) {
    QSettings entries(runKey, QSettings::NativeFormat);
    const auto key = QCoreApplication::applicationName();
    entries.remove(QStringLiteral("CodexAntigravityBootAnimation"));
    if (enable)
        entries.setValue(key, "\"" + QDir::toNativeSeparators(QCoreApplication::applicationFilePath()) + "\" --quiet");
    else entries.remove(key);
    entries.sync();
    return entries.status() == QSettings::NoError;
}
#endif
} // namespace

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("AuraStage");
    app.setApplicationDisplayName(title);
    const QIcon icon(QStringLiteral(":/icons/Cat.png"));
    app.setWindowIcon(icon);
    app.setQuitOnLastWindowClosed(false);
    const auto dir = boot::dataDirectory();
    if (!QDir().mkpath(dir)) {
        QMessageBox::critical(nullptr, title, "无法创建配置目录。\n" + dir);
        return 1;
    }

    // Share the macOS lock with the installed Swift version as well.
#ifdef Q_OS_MACOS
    QFile lock(dir + "/.lock");
    const bool acquired = lock.open(QIODevice::ReadWrite) && flock(lock.handle(), LOCK_EX | LOCK_NB) == 0;
#else
    QLockFile lock(dir + "/.desktop.lock");
    lock.setStaleLockTime(0);
    const bool acquired = lock.tryLock();
#endif
    // Darwin limits the entire Unix socket path (including TMPDIR) to 104 bytes.
    const auto endpoint = QStringLiteral("caba-settings-v2");
    if (!acquired) {
        QLocalSocket socket;
        socket.connectToServer(endpoint);
        if (!socket.waitForConnected(500))
            QMessageBox::information(nullptr, title, "无法取得单实例锁。若旧版正在运行，请先从菜单栏退出旧版。");
        return 0;
    }
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(endpoint);
    // The tray and single-instance lock are independent of second-launch IPC.
    const bool canReopen = server.listen(endpoint);
    boot::Settings settings;
    if (!settings.load()) {
        QMessageBox::critical(nullptr, title, "无法读取或保存配置，请检查 config.json 和目录权限。\n" + dir);
        return 1;
    }
    boot::setThemePalette(settings.themePalette());
    boot::Controller controller(settings);
    QPointer<QWidget> panel;
    const auto showSettings = [&] {
        if (!panel) panel = boot::createSettingsWindow(controller);
        auto *current = QApplication::activeModalWidget();
        if (!current) current = panel.data();
        current->showNormal();
        current->raise();
        current->activateWindow();
    };
    QMenu menu;
    QSystemTrayIcon tray(icon);
    tray.setToolTip(title);
    tray.setContextMenu(&menu);
    menu.addAction("设置…", showSettings);
    auto *autoStart = menu.addAction("登录时启动");
    autoStart->setCheckable(true);
    autoStart->setChecked(loginEnabled());
    QObject::connect(autoStart, &QAction::triggered, &menu, [autoStart](bool checked) {
        if (!setLogin(checked)) {
            autoStart->setChecked(loginEnabled());
            QMessageBox::warning(nullptr, title, "无法更新登录启动项。");
        }
    });
    menu.addSeparator();
    menu.addAction("退出 AuraStage", &app, &QApplication::quit);
    controller.reopen = showSettings;
    controller.report = [&tray](const QString &message) {
        tray.showMessage(title, message, QSystemTrayIcon::Warning);
    };
    QObject::connect(&server, &QLocalServer::newConnection, &menu, [&] {
        while (auto *client = server.nextPendingConnection()) client->deleteLater();
        showSettings();
    });
    QObject::connect(&tray, &QSystemTrayIcon::activated, &menu, [&](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::DoubleClick) showSettings();
    });
    tray.show();
    if (!canReopen) tray.showMessage(title, "无法接收第二个进程的请求，可从托盘打开设置。");
    if (!app.arguments().contains("--quiet") || !QSystemTrayIcon::isSystemTrayAvailable()) showSettings();
    const int result = app.exec();
    controller.reopen = {};
    delete panel.data();
    controller.report = {};
    return result;
}
