// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Playback.h"
#include <QElapsedTimer>

namespace boot {
class Controller final : public QObject {
public:
    explicit Controller(Settings &settings);
    const Profiles &profiles() const { return settings_.values(); }
    QString videoDirectory() const { return settings_.videoDirectory(); }
    bool setVideoDirectory(const QString &path) { return settings_.setVideoDirectory(path); }
    ThemePalette themePalette() const { return settings_.themePalette(); }
    bool setThemePalette(ThemePalette palette) { return settings_.setThemePalette(palette); }
    bool save(const Profiles &profiles, const Selection &reapplyLoops = {});
    bool applyVideo(const Selection &targets, VideoRole role, const QString &path);
    void adjust(App app, const Profile &profile);
    QString preview(const Selection &targets, bool intro, bool idleOnly = false);
    bool looping(App app) const { return targets_[index(app)].playback.looping(); }
    void stop(const Selection &targets);
    std::function<void(const QString &)> report;
    std::function<void()> reopen;
private:
    struct Target {
        Target(App app) : playback(app) {}
        Playback playback;
        Window last;
        qint64 pendingUntil = 0;
        qint64 settlingUntil = 0;
    };
    void changed(Change change);
    void refresh();
    void schedule(int delay);
    Settings &settings_;
    std::array<Target, 2> targets_{App::Codex, App::Antigravity};
    QElapsedTimer elapsed_;
    QTimer timer_;
    bool sleeping_ = false;
#ifdef Q_OS_MACOS
    bool refreshing_ = false;
#endif
    std::unique_ptr<Monitor> monitor_;
};
} // namespace boot
