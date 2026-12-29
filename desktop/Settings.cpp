// SPDX-License-Identifier: GPL-3.0-only
#include "Settings.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>

namespace boot {
QString name(App app) {
    return app == App::Codex ? QStringLiteral("Codex") : QStringLiteral("Antigravity");
}

static QString settingsParent() {
#ifdef Q_OS_MACOS
    return QDir::homePath() + "/Library/Application Support";
#else
    // Legacy Windows editions use Environment.SpecialFolder.ApplicationData (roaming).
    return QFileInfo(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).absolutePath();
#endif
}

QString dataDirectory() {
    return settingsParent() + "/CodexAntigravityBootAnimation";
}

QString defaultVideoDirectory() {
    return QDir(dataDirectory()).filePath("WorkshopVideos");
}

QString Settings::videoDirectory() const {
    const auto path = QDir::fromNativeSeparators(original_.value("videoDirectory").toString());
    return path.isEmpty() ? defaultVideoDirectory() : path;
}

bool Settings::setVideoDirectory(const QString &path) {
    if (!QDir::isAbsolutePath(path) || path.startsWith(':')) return false;
    auto next = original_;
    if (path == defaultVideoDirectory()) next.remove("videoDirectory");
    else next["videoDirectory"] = path;
    return next == original_ || writeConfig(next);
}

ThemePalette Settings::themePalette() const {
    const auto value = original_.value("themePalette").toString();
    if (value == "ocean") return ThemePalette::Ocean;
    if (value == "neutral") return ThemePalette::Neutral;
    return ThemePalette::Aurora;
}

bool Settings::setThemePalette(ThemePalette palette) {
    auto next = original_;
    if (palette == ThemePalette::Aurora) next.remove("themePalette");
    else next["themePalette"] = palette == ThemePalette::Ocean ? QStringLiteral("ocean")
                                                               : QStringLiteral("neutral");
    return next == original_ || writeConfig(next);
}

static QString configuredVideo(const QJsonValue &value) {
    const auto path = QDir::fromNativeSeparators(value.toString());
    // A removable drive may be offline at startup. Keep its path without probing it.
    if (path.startsWith(':') || !QDir::isAbsolutePath(path) || !path.endsWith(".mp4", Qt::CaseInsensitive))
        return {};
    return path;
}

static Profile decode(App app, const QJsonObject &json) {
    Profile p;
    p.playIntro = json["playIntro"].toBool(json["enabled"].toBool(true));
    p.loopBackground = json["loopBackground"].toBool(true);
    const auto mode = json["inactiveLoopBehavior"].toString();
    if (mode == "pauseAndHide") p.inactive = Inactive::Hide;
    else if (mode == "pauseKeepingFrame" || (mode.isEmpty() && json["pauseWhenInactive"].toBool()))
        p.inactive = Inactive::KeepFrame;
    p.introVideo = configuredVideo(json["introVideoPath"]);
    p.loopVideo = configuredVideo(json["loopVideoPath"]);
    p.opacity = std::clamp(json["residualAlpha"].toDouble(p.opacity), 0., 1.);
    p.volume = std::clamp(json["introVolume"].toDouble(p.volume), 0., 1.);
    p.fadeDuration = std::clamp(json["fadeDurationSeconds"].toDouble(p.fadeDuration), 0., 60.);
    p.subtitleFade = std::max(0., json["subtitleFadeSeconds"].toDouble(p.subtitleFade));
    p.widthRatio = std::clamp(json["subtitleWidthRatio"].toDouble(p.widthRatio), .01, 1.);
    if (json["showSubtitles"].toBool(app == App::Codex)) {
        for (const auto &value : json["subtitles"].toArray()) {
            const auto item = value.toObject();
            Subtitle sub{item["text"].toString(), item["start"].toDouble(), item["end"].toDouble()};
            // These cues belonged to the old bundled clips. Preserve custom captions and the raw JSON.
            if ((sub.text == "Every answer... is already in my hand." && sub.start == 3.2 && sub.end == 7.2)
                || (sub.text == "Now tell me yours." && sub.start == 8.9 && sub.end == 11.3)
                || (sub.text == "All I lack... is your question." && sub.start == 8.65 && sub.end == 11.6)
                || (sub.text == "Where twin stars align, my blades carve a new horizon." && sub.start == 2.68 && sub.end == 6.86)
                || (sub.text == "Ready to rewrite the universe?" && sub.start == 8 && sub.end == 10.2))
                continue;
            if (!sub.text.isEmpty() && sub.start >= 0 && sub.end > sub.start)
                p.subtitles.append(sub);
        }
    }
    return p;
}

static QJsonObject encode(const Profile &p, QJsonObject json) {
    json["playIntro"] = p.playIntro;
    json["loopBackground"] = p.loopBackground;
    json["inactiveLoopBehavior"] = p.inactive == Inactive::KeepFrame ? "pauseKeepingFrame"
        : p.inactive == Inactive::Hide ? "pauseAndHide" : "continuePlaying";
    if (p.introVideo.isEmpty()) json.remove("introVideoPath");
    else json["introVideoPath"] = p.introVideo;
    if (p.loopVideo.isEmpty()) json.remove("loopVideoPath");
    else json["loopVideoPath"] = p.loopVideo;
    json["residualAlpha"] = p.opacity;
    json["introVolume"] = p.volume;
    json["fadeDurationSeconds"] = p.fadeDuration;
    return json;
}

static bool readObject(const QString &path, QJsonObject &result) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto json = QJsonDocument::fromJson(file.readAll());
    if (!json.isObject()) return false;
    result = json.object();
    return true;
}

bool Settings::load() {
    const QString path = dataDirectory() + "/config.json";
    const bool exists = QFileInfo::exists(path);
    // Never overwrite unreadable user settings with defaults.
    if (exists && !readObject(path, original_)) return false;
    for (App app : apps) {
        const auto key = name(app).toLower();
        if (exists && !original_.value(key).isObject()) return false;
        auto json = original_.value(key).toObject();
        if (!exists) {
            const auto legacy = settingsParent() + (app == App::Codex
                ? "/GPTBootAnimation/config.json" : "/AntigravityBootAnimation/config.json");
            if (QFileInfo::exists(legacy) && !readObject(legacy, json)) return false;
            original_[key] = json;
        }
        profiles_[index(app)] = decode(app, json);
    }
    return exists || save(profiles_);
}

bool Settings::save(const Profiles &profiles) {
    auto next = original_;
    for (App app : apps) {
        const auto key = name(app).toLower();
        next[key] = encode(profiles[index(app)], next.value(key).toObject());
    }
    if (!writeConfig(next)) return false;
    profiles_ = profiles;
    return true;
}

bool Settings::writeConfig(const QJsonObject &next) {
    QSaveFile file(dataDirectory() + "/config.json");
    const auto bytes = QJsonDocument(next).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return false;
    original_ = next;
    return true;
}
} // namespace boot
