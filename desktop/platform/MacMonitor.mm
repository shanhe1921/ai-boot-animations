// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import <QuartzCore/QuartzCore.h>

#include "../platform.h"
#include <unistd.h>
#include <utility>
#include <vector>

namespace {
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
    bool hasTarget;
@private
    id mouseMonitor;
    unsigned sleeping;
    bool geometryPending;
    CFTimeInterval recheckAt;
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
        NSWorkspaceDidActivateApplicationNotification, NSWorkspaceDidHideApplicationNotification,
        NSWorkspaceDidUnhideApplicationNotification, NSWorkspaceActiveSpaceDidChangeNotification,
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
    NSEventMask dragEvents = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseDragged | NSEventMaskLeftMouseUp;
    mouseMonitor = [NSEvent addGlobalMonitorForEventsMatchingMask:dragEvents
        handler:^(NSEvent *) {
            BootWorkspaceObserver *observer = weakSelf;
            if (!observer || !observer->hasTarget || observer->sleeping || observer->geometryPending) return;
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
    if ([name isEqual:NSWorkspaceDidLaunchApplicationNotification]
        || [name isEqual:NSWorkspaceDidTerminateApplicationNotification]) {
        if (![app.bundleIdentifier isEqual:bundleId(boot::App::Codex)]
            && ![app.bundleIdentifier isEqual:bundleId(boot::App::Antigravity)]) return;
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
        if (!previous) notify(Change::Sleep);
        else if (!sleeping) notify(Change::Wake);
        return;
    }
    if (!hasTarget) return;
    const bool changingSpace = [name isEqual:NSWorkspaceActiveSpaceDidChangeNotification];
    if (changingSpace || [name isEqual:NSWorkspaceDidActivateApplicationNotification]) {
        // WindowServer can still report the previous Space or stacking order.
        recheckAt = CACurrentMediaTime() + 0.3;
        if (changingSpace) spaceChangeUntil = recheckAt;
        __weak BootWorkspaceObserver *weakSelf = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
            BootWorkspaceObserver *observer = weakSelf;
            if (observer && !observer->sleeping && CACurrentMediaTime() >= observer->recheckAt)
                observer->notify(Change::Visibility);
        });
    }
    notify(Change::Visibility);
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
            NSString *prefix = @"boot-overlay-";
            if ([ident hasPrefix:prefix]) {
                const auto targetId = static_cast<quintptr>([[ident substringFromIndex:prefix.length] longLongValue]);
                if (targetId) stack.panels.push_back({targetId, windowLayer, currentOrder});
                continue;
            }
        }
        // Higher levels already sit above our normal-level panels.
        if (windowLayer != NSNormalWindowLevel) continue;
        CGRect r;
        if (!CGRectMakeWithDictionaryRepresentation(
                (__bridge CFDictionaryRef)entry[(__bridge NSString *)kCGWindowBounds], &r)) continue;
        // Quartz measures from the top of the primary screen, AppKit from the bottom.
        const QRect bounds(qRound(r.origin.x), qRound(height - CGRectGetMaxY(r)),
                           qRound(r.size.width), qRound(r.size.height));
        stack.layers.push_back({pid, windowNumber, bounds, currentOrder});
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
                    if (layer.owner != window.pid || layer.bounds.width() < 300 || layer.bounds.height() < 200) continue;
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
                    if (nearestBlocker && (panel.level > NSNormalWindowLevel || panel.order < nearestBlocker->order)) {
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
            }
            return result;
        }
    }
};
}

bool canPresentOverlay(const Window &target)
{
    if (!target.id || target.occluded) return false;
    const auto stack = screenWindows(static_cast<CGWindowID>(target.id));
    for (const auto &layer : stack.layers) {
        if (layer.id == target.id) return layer.owner == target.pid && layer.bounds == target.bounds;
        if (!layer.bounds.intersects(target.bounds)) continue;
        // Reject a stale mask if a new window now intersects the exposed region.
        if (target.clip.isEmpty() || target.clip.intersects(layer.bounds.translated(-target.bounds.topLeft())))
            return false;
    }
    return false;
}

std::unique_ptr<Monitor> monitor(Notify notify)
{
    return std::make_unique<MacMonitor>(std::move(notify));
}
} // namespace boot
