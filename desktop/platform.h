// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QImage>
#include <QObject>
#include <QRect>
#ifdef Q_OS_MACOS
#include <CoreGraphics/CGWindowLevel.h>
#include <QRegion>
#endif
#include <QString>
#include <array>
#include <functional>
#include <memory>

class QWidget;

namespace boot {
enum class App { Codex, Antigravity };
constexpr int index(App app) { return static_cast<int>(app); }
constexpr std::array apps{App::Codex, App::Antigravity};

// Native desktop coordinates. A running app with no visible window has id == 0.
struct Window {
    qint64 pid = 0;
    quintptr id = 0;
    QRect bounds;
    bool focused = false;
    bool occluded = false;
    bool dragging = false;
#ifdef Q_OS_MACOS
    // Only partially covered windows need a mask, in local AppKit coordinates.
    QRegion clip;
    bool misplaced = false;
    quint64 foregroundRevision = 0;
    bool checkOverlap = false;
#endif
};
using Snapshot = std::array<Window, 2>;
enum class Change { Applications, Visibility, Geometry, Sleep, Wake, Reopen, Stacking };
using Notify = std::function<void(Change)>;

class Monitor {
public:
    virtual ~Monitor() = default;
    // Called on the GUI thread. Report running pids even when windows are hidden.
    virtual Snapshot snapshot() = 0;
};
std::unique_ptr<Monitor> monitor(Notify notify);
#ifdef Q_OS_MACOS
inline constexpr CGWindowLevel raisedLoopLevel = kCGNormalWindowLevel + 1;
bool isForegroundTarget(const Window &target);
// Empty if the target disappeared or the current mask would expose another window.
QRect verifiedOverlayBounds(const Window &target);
#endif

struct Callbacks {
    // Delivered asynchronously on the GUI thread, never after destruction.
    std::function<void()> ready, ended, failed, skip;
};

class Surface {
public:
    virtual ~Surface() = default;
    virtual void place(const Window &window) = 0;
    virtual void show(bool visible) = 0;
    virtual void setOpacity(double opacity) = 0;
    virtual void setVolume(double volume) = 0;
    virtual void setPlaying(bool playing) = 0;
    virtual void setInteractive(bool intro) = 0; // skip button & block clicks during intro
    virtual void subtitle(const QString &text, double alpha, double widthRatio) = 0;
    virtual double seconds() const = 0;
    virtual double duration() const = 0;
};
// One native video layer per surface. Load asynchronously, loop via system APIs.
// If host != nullptr, embed a muted preview in the QWidget instead of an overlay.
std::unique_ptr<Surface> openVideo(const QString &file, bool loop, Callbacks callbacks,
                                   QWidget *host = nullptr);
// Called off the GUI thread for local MP4 validation and gallery thumbnails.
QImage poster(const QString &file, QSize maximumSize);

} // namespace boot
