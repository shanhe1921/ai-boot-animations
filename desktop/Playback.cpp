// SPDX-License-Identifier: GPL-3.0-only
// Playback settings and opening sequence based on the original work by wynneceles.
#include "Playback.h"
#include <QSignalBlocker>
#include <algorithm>

namespace boot {
Playback::Playback(App app) : app_(app) {
    clock_.setSingleShot(true);
    clock_.setTimerType(Qt::PreciseTimer);
    connect(&clock_, &QTimer::timeout, this, &Playback::updateIntro);
    fade_.setEasingCurve(QEasingCurve::InOutQuad);
    connect(&fade_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        applyOpacity(value.toDouble());
    });
    connect(&fade_, &QVariantAnimation::finished, this, [this] {
        if (stopping_) reset();
    });
    skipFade_.setDuration(900);
    skipFade_.setStartValue(1.);
    skipFade_.setEndValue(0.);
    skipFade_.setEasingCurve(QEasingCurve::InOutQuad);
    connect(&skipFade_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
        if (intro_) intro_->setOpacity(v.toDouble());
        if (loop_) loop_->setOpacity(opacity_ * (1 - v.toDouble()));
    });
    connect(&skipFade_, &QVariantAnimation::finished, this, [this] {
        intro_.reset();
        if (!loopReady_) {
            revealed_ = false;
            applyOpacity(0);
        }
    });
}

void Playback::start(const Window &window, const Profile &profile, bool intro) {
    if (profile.videoPath(intro ? VideoRole::Intro : VideoRole::Loop).isEmpty()) return;
    reset();
    active_ = true;
    window_ = window;
    profile_ = profile;
    inLoop_ = !intro;
    if (!intro) {
        opacity_ = 0;
        display();
        return;
    }
    opacity_ = 1;
    Callbacks callbacks;
    callbacks.ready = [this] {
        if (stopping_ || inLoop_ || introReady_) return;
        introReady_ = true;
        display();
        if (!sleeping_) updateIntro();
    };
    callbacks.ended = [this] { enterLoop(false); };
    callbacks.skip = [this] { enterLoop(true); };
    callbacks.failed = [this] {
        if (stopping_ || inLoop_) return;
        report(name(app_) + " 开屏视频不可用，请检查文件或重新选择。");
        intro_.reset();
        enterLoop(false);
    };
    intro_ = openVideo(profile_.introVideo, false, std::move(callbacks));
    if (!intro_) {
        report(name(app_) + " 无法创建开屏播放器。");
        enterLoop(false);
        return;
    }
    intro_->place(window_);
    intro_->setOpacity(1);
    intro_->setInteractive(true);
    intro_->setVolume(profile_.volume);
    intro_->setPlaying(window_.id && !window_.occluded);
}

void Playback::updateIntro() {
    if (!intro_ || !introReady_ || stopping_ || inLoop_ || sleeping_ || !window_.id || window_.occluded) return;
    const double t = intro_->seconds();
    const double duration = intro_->duration();
    double next = duration;
    if (profile_.loopEnabled() && !loopFailed_ && duration > 0) {
        // The old clips had fixed cue points. Let even a short user clip play
        // at full opacity for at least three quarters of its actual duration.
        const double fadeAt = duration - std::min(profile_.fadeDuration, duration * .25);
        if (!revealed_) {
            if (t >= fadeAt) {
                revealed_ = true;
                intro_->setInteractive(false);
                fade(profile_.opacity, std::max(0., duration - t));
            } else next = fadeAt;
        }
        if (!loop_) {
            if (duration - t <= .75) loadLoop();
            else next = std::min(next, duration - .75);
        }
    }

    // The platform signals end of media. No polling is needed after the last cue.
    QString text;
    double alpha = 0;
    if (!profile_.subtitles.isEmpty()) {
        for (const auto &sub : profile_.subtitles) {
            if (sub.start > t) {
                next = std::min(next, sub.start);
            } else if (t < sub.end && text.isEmpty()) {
                text = sub.text;
                const double f = profile_.subtitleFade;
                alpha = f > 0 ? std::min({1., (t - sub.start) / f, (sub.end - t) / f}) : 1.;
                if (f > 0 && (t < sub.start + f || t >= sub.end - f))
                    next = std::min(next, t + .033);
                else next = std::min(next, sub.end - f);
            }
        }
        intro_->subtitle(text, alpha, profile_.widthRatio);
    }
    if (next > t && next < duration)
        clock_.start(qRound(std::clamp(next - t, .01, 60.) * 1000));
}

void Playback::enterLoop(bool skipped) {
    if (inLoop_ || stopping_ || !active_) return;
    clock_.stop();
    if (!profile_.loopEnabled() || loopFailed_) {
        stop(!intro_);
        return;
    }
    inLoop_ = true;
    if (!intro_) {
        fade_.stop();
        revealed_ = false;
        applyOpacity(0);
        display();
        return;
    }
    intro_->setInteractive(false);
    intro_->subtitle({}, 0, profile_.widthRatio);
    intro_->setPlaying(false);
    intro_->setVolume(0);
    if (skipped) {
        // The paused native surface supplies the still, without a CPU readback.
        fade_.stop();
        opacity_ = profile_.opacity;
        if (loop_) loop_->setOpacity(0);
        skipFade_.start();
    } else if (!revealed_) {
        fade(profile_.opacity, profile_.fadeDuration);
    }
    revealed_ = true;
    display();
}

void Playback::loadLoop() {
    loopReady_ = false;
    Callbacks callbacks;
    callbacks.ready = [this] {
        if (stopping_ || loopReady_) return;
        loopReady_ = true;
        if (inLoop_) display();
    };
    callbacks.failed = [this] { loopFailed(); };
    loop_ = openVideo(profile_.loopVideo, true, std::move(callbacks));
    if (!loop_) {
        loopFailed();
        return;
    }
    if (window_.id) loop_->place(window_);
    loop_->setInteractive(false);
    loop_->setVolume(0);
    applyOpacity(opacity_);
    const bool visible = !sleeping_ && !window_.occluded && tracksGeometry();
    loop_->setPlaying(inLoop_ && visible &&
                      (window_.focused || profile_.inactive == Inactive::Continue));
}

void Playback::loopFailed() {
    if (stopping_ || !active_) return;
    loop_.reset();
    loopReady_ = false;
    // A failed preload must not cancel the intro or keep retrying on every cue.
    loopFailed_ = true;
    report(name(app_) + " 循环背景不可用，请检查文件或重新选择。");
    if (inLoop_) reset();
    else cancelHandoff();
}

void Playback::cancelHandoff() {
    if (!intro_ || inLoop_ || !revealed_) return;
    fade_.stop();
    revealed_ = false;
    applyOpacity(1);
    intro_->setInteractive(true);
}

void Playback::follow(const Window &window, bool sleeping) {
    const bool wasVisible = window_.id && !window_.occluded && !sleeping_;
    window_ = window;
    sleeping_ = sleeping;
    const bool visible = window_.id && !window_.occluded && !sleeping_;
    if (!inLoop_ && !stopping_ && wasVisible != visible) {
        if (visible) {
            if (fade_.state() == QAbstractAnimation::Paused) fade_.resume();
            if (introReady_) clock_.start(0);
        } else {
            clock_.stop();
            if (fade_.state() == QAbstractAnimation::Running) fade_.pause();
        }
    }
    display();
}

bool Playback::tracksGeometry() const {
    return active_ && window_.id &&
        (!inLoop_ || window_.focused || profile_.inactive != Inactive::Hide);
}

void Playback::display() {
    if (!active_) return;
    const bool focused = window_.id && window_.focused;
    const bool visible = !sleeping_ && !window_.occluded && tracksGeometry();
    if (intro_) {
        if (visible) intro_->place(window_);
        intro_->setPlaying(!inLoop_ && visible);
        intro_->show(visible && introReady_);
    }
    if (!inLoop_) return;
    const bool play = visible && (focused || profile_.inactive == Inactive::Continue);
    if (!visible && intro_) {
        skipFade_.stop();
        intro_.reset();
        if (loop_) loop_->setOpacity(opacity_);
    }
    if (!loop_ && !stopping_ && (visible || play)) {
        loadLoop();
        return;
    }
    if (!loop_) return;
    if (visible) loop_->place(window_);
    loop_->setPlaying(play);
    loop_->show(visible && loopReady_);
    if (loopReady_) {
        // Retain the last opening frame until the native layer can take over.
        if (skipFade_.state() == QAbstractAnimation::Stopped) intro_.reset();
        if (!revealed_ && !stopping_) {
            revealed_ = true;
            fade(profile_.opacity, profile_.fadeDuration);
        }
    }
}

void Playback::update(const Profile &profile, bool reapplyLoop) {
    if (!active_) return;
    const bool introChanged = profile_.introVideo != profile.introVideo;
    // A reselected file can have new contents even if its path is unchanged.
    const bool loopChanged = profile_.loopVideo != profile.loopVideo || (reapplyLoop && !profile.loopVideo.isEmpty());
    const bool handoffChanged = profile_.loopEnabled() != profile.loopEnabled();
    const bool opacityChanged = profile_.opacity != profile.opacity;
    if (stopping_) {
        if ((intro_ && introChanged) || (loop_ && loopChanged)) reset();
        return;
    }
    profile_ = profile;
    if (inLoop_ && profile_.loopVideo.isEmpty()) {
        reset();
        return;
    }
    if (loopChanged || (!inLoop_ && handoffChanged)) {
        loop_.reset();
        loopReady_ = loopFailed_ = false;
        if (!profile_.loopEnabled()) cancelHandoff();
    }
    if (intro_ && introChanged) {
        // Replacing an opening clip never starts the new one without a launch or preview.
        skipFade_.stop();
        intro_.reset();
        introReady_ = false;
        if (!inLoop_) {
            enterLoop(false);
            return;
        }
        applyOpacity(opacity_);
    }
    if (intro_ && !inLoop_) intro_->setVolume(profile_.volume);
    if (opacityChanged && revealed_) fade(profile_.opacity, 0);
    if (!inLoop_ && introReady_ && !sleeping_ && (loopChanged || handoffChanged)) clock_.start(0);
    display();
}

void Playback::applyOpacity(double alpha) {
    opacity_ = alpha;
    const bool skipping = skipFade_.state() == QAbstractAnimation::Running;
    if (intro_ && !skipping) {
        intro_->setOpacity(alpha);
        if (stopping_) intro_->setVolume(profile_.volume * alpha);
    }
    if (loop_) loop_->setOpacity(skipping ? alpha * (1 - skipFade_.currentValue().toDouble()) : alpha);
}

void Playback::fade(double target, double seconds) {
    fade_.stop();
    const int milliseconds = qRound(seconds * 1000);
    if (milliseconds <= 0) {
        applyOpacity(target);
        return;
    }
    QSignalBlocker block(&fade_);
    fade_.setDuration(milliseconds);
    fade_.setStartValue(opacity_);
    fade_.setEndValue(target);
    fade_.setCurrentTime(0);
    block.unblock();
    fade_.start();
}

void Playback::stop(bool immediately) {
    if (!active_) return;
    if (immediately || !window_.id || !opacity_ || (!inLoop_ && !introReady_)
        || skipFade_.state() == QAbstractAnimation::Running) {
        reset();
        return;
    }
    dismiss(.4);
}

void Playback::dismiss(double seconds) {
    if (stopping_) return;
    stopping_ = true;
    clock_.stop();
    skipFade_.stop();
    if (intro_) {
        intro_->setInteractive(false);
        intro_->subtitle({}, 0, profile_.widthRatio);
    }
    fade(0, seconds);
}

void Playback::reset() {
    if (!active_) return;
    clock_.stop();
    fade_.stop();
    skipFade_.stop();
    loop_.reset();
    intro_.reset();
    active_ = sleeping_ = stopping_ = false;
    introReady_ = revealed_ = inLoop_ = loopReady_ = loopFailed_ = false;
    finished();
}
} // namespace boot
