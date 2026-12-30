// SPDX-License-Identifier: GPL-3.0-only
#include "Controller.h"
#ifdef Q_OS_MACOS
#include <QScopedValueRollback>
#endif

namespace boot {
Controller::Controller(Settings &settings) : settings_(settings) {
    elapsed_.start();
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &Controller::refresh);
    monitor_ = monitor([this](Change reason) { changed(reason); });
    const auto running = monitor_->snapshot();
    for (App app : apps) {
        auto &t = targets_[index(app)];
        // Do not replay an intro for a process that predates the tray app.
        t.last = running[index(app)];
        t.playback.report = [this](const QString &message) {
            if (report) report(message);
        };
        t.playback.finished = [this] { schedule(0); };
    }
}

void Controller::schedule(int delay) {
    if (sleeping_ || (timer_.isActive() && timer_.remainingTime() <= delay)) return;
    timer_.setTimerType(delay <= 80 ? Qt::PreciseTimer : Qt::CoarseTimer);
    timer_.start(delay);
}

void Controller::changed(Change change) {
    if (change == Change::Reopen) {
        if (reopen) reopen();
        return;
    }
    if (change == Change::Sleep) {
        sleeping_ = true;
        timer_.stop();
        for (auto &target : targets_) target.playback.follow({}, true);
        return;
    }
    if (change == Change::Wake) sleeping_ = false;
#ifdef Q_OS_MACOS
    if (change == Change::Stacking) {
        // Reconcile the visible panel within the focus/pointer event. WindowServer
        // may finish the click's ordering after the workspace notification.
        if (!refreshing_ && (targets_[0].playback.looping() || targets_[1].playback.looping())) {
            refresh();
            schedule(16);
            return;
        }
        change = Change::Visibility;
    }
#endif
    if (change == Change::Geometry && !targets_[0].playback.tracksGeometry() &&
        !targets_[1].playback.tracksGeometry()) return;
    if ((change == Change::Geometry || change == Change::Visibility) &&
        !targets_[0].playback.active() && !targets_[1].playback.active() &&
        !targets_[0].pendingUntil && !targets_[1].pendingUntil) return;
    // Coalesce movement events across applications. Activation is time-sensitive.
    schedule(change == Change::Geometry ? 16 : 0);
}

void Controller::refresh() {
    if (sleeping_) return;
#ifdef Q_OS_MACOS
    QScopedValueRollback<bool> guard(refreshing_, true);
#endif
    const auto windows = monitor_->snapshot();
    const auto now = elapsed_.elapsed();
    for (App app : apps) {
        auto &t = targets_[index(app)];
        const Window &w = windows[index(app)];
        const Profile &p = profiles()[index(app)];
        const bool canStart = p.introEnabled() || p.loopEnabled();
        if (w.pid != t.last.pid) {
            t.playback.stop(true);
            t.pendingUntil = w.pid && canStart ? now + 30000 : 0;
            t.settlingUntil = 0;
        }
        if (t.pendingUntil) {
            if (now >= t.pendingUntil || !canStart)
                t.pendingUntil = 0;
            else if (w.id) {
                t.pendingUntil = 0;
                t.playback.start(w, p, p.introEnabled());
            } else {
                schedule(80);
            }
        } else if (t.playback.active()) {
            auto visible = w;
#ifdef Q_OS_MACOS
            // A translation may arrive just after mouse-up. Only a new window or
            // a non-interactive size change needs the Dock transition delay.
            if (!w.id || w.dragging || t.last.dragging) t.settlingUntil = 0;
            else if (w.id != t.last.id || w.bounds.size() != t.last.bounds.size())
                t.settlingUntil = now + 180;
            if (now < t.settlingUntil) {
                visible.id = 0;
                schedule(30);
            } else if (w.id && w.id == t.last.id && !w.dragging &&
                       (t.last.dragging || w.bounds != t.last.bounds)) {
                // Pick up the final frame even if there is no more mouse input.
                schedule(16);
            }
#endif
            t.playback.follow(visible, false);
        }
        t.last = w;
        if (!t.playback.active()) continue;
#ifdef Q_OS_MACOS
        if (w.misplaced) schedule(100);
        else schedule(t.playback.tracksGeometry() ? 500 : 2000);
#else
        // WinEvents cover movement, focus and minimization. Check for missed events.
        schedule(2000);
#endif
    }
}

bool Controller::save(const Profiles &profiles, const Selection &reapplyLoops) {
    if (!settings_.save(profiles)) return false;
    for (App app : apps)
        targets_[index(app)].playback.update(profiles[index(app)], reapplyLoops.contains(app));
    schedule(0);
    return true;
}

bool Controller::applyVideo(const Selection &targets, VideoRole role, const QString &path) {
    auto proposed = profiles();
    for (auto app : targets) {
        auto &profile = proposed[index(app)];
        auto &video = role == VideoRole::Intro ? profile.introVideo : profile.loopVideo;
        video = path;
    }
    return save(proposed, role == VideoRole::Loop ? targets : Selection{});
}

void Controller::adjust(App app, const Profile &profile) {
    targets_[index(app)].playback.update(profile);
}

QString Controller::preview(const Selection &targets, bool intro, bool idleOnly) {
    const auto windows = monitor_->snapshot();
    QStringList unconfigured, missing;
    for (App app : targets) {
        const auto &p = profiles()[index(app)];
        auto &t = targets_[index(app)];
        if (idleOnly && (t.playback.active() || !p.loopEnabled())) continue;
        if (p.videoPath(intro ? VideoRole::Intro : VideoRole::Loop).isEmpty()) {
            unconfigured << name(app);
            continue;
        }
        const Window &w = windows[index(app)];
        if (!w.id) {
            missing << name(app);
            continue;
        }
        t.last = w;
        t.pendingUntil = 0;
        t.settlingUntil = 0;
        t.playback.start(w, p, intro);
        schedule(0);
    }
    QStringList messages;
    if (!unconfigured.isEmpty())
        messages << "请先为 " + unconfigured.join(" 和 ") + (intro ? " 选择开屏视频。" : " 选择循环背景。");
    if (!missing.isEmpty()) messages << "请先打开 " + missing.join(" 和 ") + " 的主窗口。";
    return messages.join(' ');
}

void Controller::stop(const Selection &targets) {
    for (App app : targets) {
        auto &t = targets_[index(app)];
        t.pendingUntil = 0;
        t.playback.stop(false);
    }
}
} // namespace boot
