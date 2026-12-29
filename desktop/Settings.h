// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "platform.h"
#include <QJsonObject>
#include <QStringList>

namespace boot {
enum class Inactive { Continue, KeepFrame, Hide };
enum class VideoRole { Intro, Loop };
enum class ThemePalette { Aurora, Ocean, Neutral };
struct Subtitle {
    QString text;
    double start, end;
};
struct Profile {
    bool playIntro = true;
    bool loopBackground = true;
    Inactive inactive = Inactive::Continue;
    double opacity = .25;
    double volume = 1;
    QString introVideo;
    QString loopVideo;
    double fadeDuration = 1.2;
    double subtitleFade = .5;
    double widthRatio = .6;
    QList<Subtitle> subtitles;

    const QString &videoPath(VideoRole role) const {
        return role == VideoRole::Intro ? introVideo : loopVideo;
    }
    bool introEnabled() const { return playIntro && !introVideo.isEmpty(); }
    bool loopEnabled() const { return loopBackground && !loopVideo.isEmpty(); }
};
using Profiles = std::array<Profile, 2>;
using Selection = QList<App>;

QString name(App app);
QString dataDirectory();
QString defaultVideoDirectory();

class Settings {
public:
    bool load();
    bool save(const Profiles &profiles);
    QString videoDirectory() const;
    bool setVideoDirectory(const QString &path);
    ThemePalette themePalette() const;
    bool setThemePalette(ThemePalette palette);
    const Profiles &values() const { return profiles_; }
private:
    bool writeConfig(const QJsonObject &next);
    QJsonObject original_;
    Profiles profiles_;
};
} // namespace boot
