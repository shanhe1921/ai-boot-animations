// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Settings.h"
#include <QTimer>
#include <QVariantAnimation>

namespace boot {
// One independent playback session per target. The intro clock wakes for cues and handoff.
class Playback final : public QObject {
public:
    explicit Playback(App app);
    void start(const Window &window, const Profile &profile, bool intro);
    void follow(const Window &window, bool sleeping);
    void update(const Profile &profile, bool reapplyLoop = false);
    void stop(bool immediately);
    bool active() const { return active_; }
    bool looping() const { return active_ && inLoop_ && !stopping_; }
    bool tracksGeometry() const;
    std::function<void(const QString &)> report;
    std::function<void()> finished;
private:
    void updateIntro();
    void cancelHandoff();
    void enterLoop(bool skipped);
    void loadLoop();
    void loopFailed();
    void display();
    void applyOpacity(double alpha);
    void fade(double target, double seconds);
    void dismiss(double seconds);
    void reset();

    const App app_;
    Profile profile_;
    Window window_;
    bool active_ = false, sleeping_ = false, stopping_ = false;
    bool introReady_ = false, revealed_ = false, inLoop_ = false;
    bool loopReady_ = false, loopFailed_ = false;
    double opacity_ = 0;
    std::unique_ptr<Surface> intro_, loop_;
    QTimer clock_;
    QVariantAnimation fade_;
    QVariantAnimation skipFade_;
};
} // namespace boot
