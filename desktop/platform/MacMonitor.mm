// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import <QuartzCore/QuartzCore.h>

#include "../platform.h"
#include <algorithm>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
NSString *const overlayPrefix = @"boot-overlay-";
// Main-thread only. Invalidate snapshots held by pending video callbacks
// before the controller gets its next turn on the event loop.
quint64 foregroundRevision = 1;

void withdrawRaisedLoop()
{
    ++foregroundRevision;
    for (NSWindow *panel in NSApp.windows) {
        if (panel.level == boot::raisedLoopLevel && [panel.identifier hasPrefix:overlayPrefix])
            [panel orderOut:nil];
    }
}

NSString *bundleId(boot::App app)
{
    return app == boot::App::Codex ? @"com.openai.codex" : @"com.google.antigravity";
}
}

@interface BootWorkspaceObserver : NSObject {
@public
    boot::Notify notify;
    CFTimeInterval refreshApplicationsAt;
    CFTimeInterval spaceChangeUntil;
    CFTimeInterval recheckAt;
    boot::Snapshot pointerTargets;
    quintptr pointerWindow;
    bool hasTarget;
@private
    id mouseMonitor;
    unsigned sleeping;
    bool geometryPending;
}
- (void)workspaceChanged:(NSNotification *)note;
- (void)processChange:(NSNotification *)note;
- (void)reopen:(NSAppleEventDescriptor *)event reply:(NSAppleEventDescriptor *)reply;
@end

@implementation BootWorkspaceObserver
- (instancetype)init
{
    self = [super init];
    if (!self) return nil;
    NSNotificationCenter *workspace = NSWorkspace.sharedWorkspace.notificationCenter;
    for (NSNotificationName name in @[
        NSWorkspaceDidLaunchApplicationNotification, NSWorkspaceDidTerminateApplicationNotification,
        NSWorkspaceDidActivateApplicationNotification, NSWorkspaceDidDeactivateApplicationNotification,
        NSWorkspaceDidHideApplicationNotification, NSWorkspaceDidUnhideApplicationNotification,
        NSWorkspaceActiveSpaceDidChangeNotification,
        NSWorkspaceWillSleepNotification, NSWorkspaceDidWakeNotification,
        NSWorkspaceScreensDidSleepNotification, NSWorkspaceScreensDidWakeNotification,
        NSWorkspaceSessionDidResignActiveNotification, NSWorkspaceSessionDidBecomeActiveNotification
    ]) {
        [workspace addObserver:self selector:@selector(workspaceChanged:) name:name object:nil];
    }
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(workspaceChanged:)
                                              name:NSApplicationDidChangeScreenParametersNotification
                                            object:nil];
    __weak BootWorkspaceObserver *weakSelf = self;
    NSEventMask mouseEvents = NSEventMaskMouseMoved | NSEventMaskLeftMouseDown
        | NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp;
    mouseMonitor = [NSEvent addGlobalMonitorForEventsMatchingMask:mouseEvents
        handler:^(NSEvent *event) {
            BootWorkspaceObserver *observer = weakSelf;
            if (!observer || !observer->hasTarget || observer->sleeping) return;
            if (event.type == NSEventTypeMouseMoved || event.type == NSEventTypeLeftMouseDown) {
                // Watch both windows before a click. App activation arrives too late
                // to protect the first frame when switching between adjacent windows.
                const NSPoint point = NSEvent.mouseLocation;
                quintptr underPointer = 0;
                for (const auto &candidate : observer->pointerTargets) {
                    if (candidate.id && NSPointInRect(point, candidate.bounds.toCGRect())) {
                        underPointer = candidate.id;
                        break;
                    }
                }
                if (underPointer != observer->pointerWindow) {
                    // Let the surface lower in place if the old target is still clear.
                    if (observer->pointerWindow) ++foregroundRevision;
                    observer->pointerWindow = underPointer;
                    observer->notify(boot::Change::Stacking);
                    return;
                }
                if (event.type == NSEventTypeMouseMoved) return;
            }
            if (observer->geometryPending) return;
            observer->geometryPending = true;
            dispatch_async(dispatch_get_main_queue(), ^{
                BootWorkspaceObserver *current = weakSelf;
                if (!current) return;
                current->geometryPending = false;
                if (!current->sleeping) current->notify(boot::Change::Geometry);
            });
        }];
    return self;
}

- (void)reopen:(NSAppleEventDescriptor *)event reply:(NSAppleEventDescriptor *)reply
{
    notify(boot::Change::Reopen);
}

- (void)workspaceChanged:(NSNotification *)note
{
    if (NSThread.isMainThread) {
        [self processChange:note];
        return;
    }
    __weak BootWorkspaceObserver *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        BootWorkspaceObserver *observer = weakSelf;
        if (observer) [observer processChange:note];
    });
}

- (void)processChange:(NSNotification *)note
{
    using boot::Change;
    NSNotificationName name = note.name;
    NSRunningApplication *app = note.userInfo[NSWorkspaceApplicationKey];
    const bool trackedApp = [app.bundleIdentifier isEqual:bundleId(boot::App::Codex)]
        || [app.bundleIdentifier isEqual:bundleId(boot::App::Antigravity)];
    if ([name isEqual:NSWorkspaceDidLaunchApplicationNotification]
        || [name isEqual:NSWorkspaceDidTerminateApplicationNotification]) {
        if (!trackedApp) return;
        refreshApplicationsAt = 0;
        notify(Change::Applications);
        return;
    }

    // Display sleep, system sleep and session switches can overlap.
    unsigned previous = sleeping;
    if ([name isEqual:NSWorkspaceWillSleepNotification]) sleeping |= 1;
    else if ([name isEqual:NSWorkspaceDidWakeNotification]) sleeping &= ~1u;
    else if ([name isEqual:NSWorkspaceScreensDidSleepNotification]) sleeping |= 2;
    else if ([name isEqual:NSWorkspaceScreensDidWakeNotification]) sleeping &= ~2u;
    else if ([name isEqual:NSWorkspaceSessionDidResignActiveNotification]) sleeping |= 4;
    else if ([name isEqual:NSWorkspaceSessionDidBecomeActiveNotification]) sleeping &= ~4u;
    if (previous || sleeping) {
        if (!previous) {
            pointerWindow = 0;
            pointerTargets = {};
            withdrawRaisedLoop();
            notify(Change::Sleep);
        } else if (!sleeping) notify(Change::Wake);
        return;
    }
    if (!hasTarget) return;
    const bool changingSpace = [name isEqual:NSWorkspaceActiveSpaceDidChangeNotification];
    const bool activating = [name isEqual:NSWorkspaceDidActivateApplicationNotification];
    const bool deactivating = [name isEqual:NSWorkspaceDidDeactivateApplicationNotification];
    if ((activating || deactivating) && app && pointerWindow) {
        for (const auto &candidate : pointerTargets) {
            if (candidate.id != pointerWindow) continue;
            // Keep the already visible loop across the old app's deactivation
            // and this target's activation, only while the whole target is clear.
            const bool switchingToTarget = (activating && candidate.pid == app.processIdentifier)
                || (deactivating && candidate.pid != app.processIdentifier);
            if (switchingToTarget && boot::isForegroundTarget(candidate)) {
                if (activating) recheckAt = 0;
                notify(Change::Stacking);
                return;
            }
        }
    }
    if (changingSpace || activating || deactivating
        || [name isEqual:NSWorkspaceDidHideApplicationNotification]
        || [name isEqual:NSWorkspaceDidUnhideApplicationNotification]
        || [name isEqual:NSApplicationDidChangeScreenParametersNotification]) {
        // WindowServer can still report the previous Space or stacking order.
        // If activation beat the pointer event, allow a fresh, fully checked
        // front window to prepare now instead of waiting out the cooldown.
        const bool activeTarget = activating && trackedApp
            && app.processIdentifier == NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
        recheckAt = activeTarget ? 0 : CACurrentMediaTime() + 0.3;
        if (changingSpace) spaceChangeUntil = recheckAt;
        pointerWindow = 0;
        pointerTargets = {};
        // A focus change alone does not mean the target has been covered.
        // Invalidate old callbacks, then reconcile both targets synchronously.
        if (activating || deactivating) ++foregroundRevision;
        else withdrawRaisedLoop();
        __weak BootWorkspaceObserver *weakSelf = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
            BootWorkspaceObserver *observer = weakSelf;
            if (observer && !observer->sleeping && CACurrentMediaTime() >= observer->recheckAt)
                observer->notify(Change::Visibility);
        });
    }
    notify(activating || deactivating ? Change::Stacking : Change::Visibility);
}

- (void)dealloc
{
    if (mouseMonitor) [NSEvent removeMonitor:mouseMonitor];
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:self];
    [NSNotificationCenter.defaultCenter removeObserver:self];
}
@end

namespace boot {
namespace {
struct LayerWindow {
    pid_t owner;
    quintptr id;
    int level;
    QRect bounds;
    size_t order;
};

struct OverlayPanel {
    quintptr targetId;
    int level;
    size_t order;
};

struct WindowStack {
    std::vector<LayerWindow> layers;
    std::vector<OverlayPanel> panels;
};

WindowStack screenWindows(CGWindowID target = kCGNullWindowID)
{
    const CGFloat height = NSScreen.screens.firstObject.frame.size.height;
    const pid_t ownPid = getpid();
    const auto options = target ? kCGWindowListOptionOnScreenAboveWindow | kCGWindowListOptionIncludingWindow
                                : kCGWindowListOptionOnScreenOnly;
    NSArray *list = CFBridgingRelease(CGWindowListCopyWindowInfo(options | kCGWindowListExcludeDesktopElements, target));
    WindowStack stack;
    stack.layers.reserve(list.count);
    size_t order = 0;
    for (NSDictionary *entry in list) {
        const size_t currentOrder = order++;
        const int windowLayer = [entry[(__bridge NSString *)kCGWindowLayer] intValue];
        const pid_t pid = [entry[(__bridge NSString *)kCGWindowOwnerPID] intValue];
        if ([entry[(__bridge NSString *)kCGWindowAlpha] doubleValue] <= 0) continue;
        const auto windowNumber = [entry[(__bridge NSString *)kCGWindowNumber] unsignedIntValue];
        if (windowNumber == target && ![entry[(__bridge NSString *)kCGWindowIsOnscreen] boolValue]) continue;
        if (pid == ownPid) {
            NSWindow *ownWindow = [NSApp windowWithWindowNumber:windowNumber];
            if (!ownWindow) continue;
            NSString *ident = ownWindow.identifier;
            if ([ident hasPrefix:overlayPrefix]) {
                const auto targetId = static_cast<quintptr>([[ident substringFromIndex:overlayPrefix.length] longLongValue]);
                if (targetId) stack.panels.push_back({targetId, windowLayer, currentOrder});
                continue;
            }
        }
        // A window at the loop's own level must also prevent elevation.
        if (windowLayer != NSNormalWindowLevel && windowLayer != raisedLoopLevel) continue;
        CGRect r;
        if (!CGRectMakeWithDictionaryRepresentation(
                (__bridge CFDictionaryRef)entry[(__bridge NSString *)kCGWindowBounds], &r)) continue;
        // Quartz measures from the top of the primary screen, AppKit from the bottom.
        const QRect bounds(qRound(r.origin.x), qRound(height - CGRectGetMaxY(r)),
                           qRound(r.size.width), qRound(r.size.height));
        if (bounds.isEmpty()) continue;
        stack.layers.push_back({pid, windowNumber, windowLayer, bounds, currentOrder});
    }
    return stack;
}

class MacMonitor final : public Monitor {
    BootWorkspaceObserver *observer = [BootWorkspaceObserver new];
    std::array<pid_t, apps.size()> pids{};
    std::array<quintptr, apps.size()> unsafeTargets{};

public:
    explicit MacMonitor(Notify callback)
    {
        observer->notify = std::move(callback);
        [NSAppleEventManager.sharedAppleEventManager setEventHandler:observer
            andSelector:@selector(reopen:reply:) forEventClass:kCoreEventClass andEventID:kAEReopenApplication];
    }

    ~MacMonitor() override
    {
        [NSAppleEventManager.sharedAppleEventManager removeEventHandlerForEventClass:kCoreEventClass
            andEventID:kAEReopenApplication];
    }

    Snapshot snapshot() override
    {
        @autoreleasepool {
            Snapshot result{};
            const auto now = CACurrentMediaTime();
            const pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
            if (now >= observer->refreshApplicationsAt) {
                for (App app : apps) {
                    auto *instances = [NSRunningApplication runningApplicationsWithBundleIdentifier:bundleId(app)];
                    pids[index(app)] = instances.firstObject.processIdentifier;
                    for (NSRunningApplication *instance in instances) {
                        if (instance.processIdentifier == front) pids[index(app)] = front;
                    }
                }
                observer->refreshApplicationsAt = now + 2;
                observer->hasTarget = pids[0] || pids[1];
            }
            const auto previousPointerWindow = observer->pointerWindow;
            observer->pointerWindow = 0;
            observer->pointerTargets = {};
            if (!observer->hasTarget) return result;
            const bool dragging = (NSEvent.pressedMouseButtons & 1) != 0;
            const auto [layers, panels] = screenWindows();
            for (App app : apps) {
                auto &window = result[index(app)];
                auto &unsafeTarget = unsafeTargets[index(app)];
                window.pid = pids[index(app)];
                if (!window.pid) {
                    unsafeTarget = 0;
                    continue;
                }
                window.focused = window.pid == front;
                window.dragging = dragging;
                qint64 largest = 0;
                size_t targetIdx = layers.size();
                for (size_t i = 0; i < layers.size(); ++i) {
                    const auto &layer = layers[i];
                    if (layer.owner != window.pid || layer.level != NSNormalWindowLevel
                        || layer.bounds.width() < 300 || layer.bounds.height() < 200) continue;
                    const qint64 area = qint64(layer.bounds.width()) * layer.bounds.height();
                    if (area <= largest) continue;
                    largest = area;
                    window.id = layer.id;
                    window.bounds = layer.bounds;
                    targetIdx = i;
                }
                if (unsafeTarget != window.id) unsafeTarget = 0;
                if (!window.id) continue;
                if (now < observer->spaceChangeUntil) {
                    window.occluded = true;
                    continue;
                }
                QRegion exposed(window.bounds);
                const LayerWindow *nearestBlocker = nullptr;
                for (size_t i = 0; i < targetIdx; ++i) {
                    const auto &layer = layers[i];
                    // Other windows of the same app can cover its main window, too.
                    if (!layer.bounds.intersects(window.bounds)) continue;
                    nearestBlocker = &layer;
                    exposed -= layer.bounds;
                }
                if (!nearestBlocker) unsafeTarget = 0;
                for (const auto &panel : panels) {
                    if (panel.targetId != window.id) continue;
                    // A raised loop is withdrawn by place() as soon as overlap appears.
                    // Only latch a failure if ordinary target-relative ordering failed.
                    if (nearestBlocker && panel.level != raisedLoopLevel && panel.order < nearestBlocker->order) {
                        // A hidden panel disappears from the next snapshot. Keep it hidden
                        // until the overlap clears, even if focus or geometry changes.
                        unsafeTarget = window.id;
                    }
                    if (panel.order > layers[targetIdx].order) window.misplaced = true;
                }
                window.occluded = unsafeTarget || exposed.isEmpty();
                if (nearestBlocker && !window.occluded) {
                    exposed.translate(-window.bounds.topLeft());
                    window.clip = std::move(exposed);
                }
                if (!nearestBlocker && !window.occluded) {
                    // Only an actual pointer entry can prepare an inactive target.
                    // A stationary pointer after switching away must not raise it.
                    const bool entered = previousPointerWindow == window.id;
                    const bool frontmost = window.focused && targetIdx == 0 && now >= observer->recheckAt;
                    if ((entered || frontmost) && NSPointInRect(NSEvent.mouseLocation, window.bounds.toCGRect())) {
                        observer->pointerWindow = window.id;
                        window.foregroundRevision = foregroundRevision;
                        window.checkOverlap = targetIdx != 0;
                    }
                    observer->pointerTargets[index(app)] = window;
                }
            }
            return result;
        }
    }
};
}

bool isForegroundTarget(const Window &target)
{
    if (!target.id || target.bounds.isEmpty() || target.foregroundRevision != foregroundRevision
        || !target.clip.isEmpty()) return false;
    // AppKit ignores click-through panels when hit testing. The hit alone
    // doesn't rule out a window overlapping a different part of the target.
    const NSInteger hit = [NSWindow windowNumberAtPoint:NSEvent.mouseLocation belowWindowWithWindowNumber:0];
    return hit == static_cast<NSInteger>(target.id) && verifiedOverlayBounds(target) == target.bounds;
}

QRect verifiedOverlayBounds(const Window &target)
{
    if (!target.id || target.occluded) return {};
    const auto stack = screenWindows(static_cast<CGWindowID>(target.id));
    const auto current = std::find_if(stack.layers.begin(), stack.layers.end(),
        [&target](const LayerWindow &layer) { return layer.id == target.id; });
    if (current == stack.layers.end() || current->owner != target.pid || current->level != NSNormalWindowLevel)
        return {};
    // Use the target and blockers from one sample. Never translate a stale mask.
    const QRect &bounds = current->bounds;
    if (!target.clip.isEmpty() && bounds != target.bounds) return {};
    for (auto it = stack.layers.begin(); it != current; ++it) {
        if (!it->bounds.intersects(bounds)) continue;
        if (target.clip.isEmpty() || target.clip.intersects(it->bounds.translated(-bounds.topLeft())))
            return {};
    }
    return bounds;
}

std::unique_ptr<Monitor> monitor(Notify notify)
{
    return std::make_unique<MacMonitor>(std::move(notify));
}
} // namespace boot
