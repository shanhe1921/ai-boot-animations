// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>
#import <QuartzCore/QuartzCore.h>

#include "../platform.h"
#include <QRegion>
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
    CFTimeInterval lowerUntil;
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
    if ([name isEqual:NSWorkspaceDidActivateApplicationNotification]) {
        // The stacking order reported by WindowServer lags app activation.
        lowerUntil = CACurrentMediaTime() + 0.3;
        __weak BootWorkspaceObserver *weakSelf = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
            BootWorkspaceObserver *observer = weakSelf;
            if (observer && !observer->sleeping && CACurrentMediaTime() >= observer->lowerUntil)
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

class MacMonitor final : public Monitor {
    BootWorkspaceObserver *observer = [BootWorkspaceObserver new];
    std::array<pid_t, apps.size()> pids{};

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
            const CGFloat height = NSScreen.screens.firstObject.frame.size.height;
            const pid_t ownPid = getpid();
            NSArray *list = CFBridgingRelease(CGWindowListCopyWindowInfo(
                kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID));
            std::vector<LayerWindow> layers;
            std::vector<OverlayPanel> panels;
            layers.reserve(list.count);
            size_t order = 0;
            for (NSDictionary *entry in list) {
                const size_t currentOrder = order++;
                const int windowLayer = [entry[(__bridge NSString *)kCGWindowLayer] intValue];
                const pid_t pid = [entry[(__bridge NSString *)kCGWindowOwnerPID] intValue];
                if ([entry[(__bridge NSString *)kCGWindowAlpha] doubleValue] <= 0) continue;
                const auto windowNumber = [entry[(__bridge NSString *)kCGWindowNumber] unsignedIntValue];
                if (pid == ownPid) {
                    // Track our video panels by their bound target window ID so we can detect Z-order leakage.
                    NSWindow *ownWindow = [NSApp windowWithWindowNumber:windowNumber];
                    if (!ownWindow || (ownWindow.styleMask & NSWindowStyleMaskNonactivatingPanel)) {
                        NSString *ident = ownWindow.identifier;
                        if ([ident hasPrefix:@"boot-overlay-"]) {
                            const auto targetId = static_cast<quintptr>([[ident substringFromIndex:13] longLongValue]);
                            if (targetId) panels.push_back({targetId, windowLayer, currentOrder});
                        }
                        continue;
                    }
                }
                if (windowLayer != 0) continue;
                CGRect r;
                if (!CGRectMakeWithDictionaryRepresentation(
                        (__bridge CFDictionaryRef)entry[(__bridge NSString *)kCGWindowBounds], &r)) continue;
                // Quartz measures from the top of the primary screen, AppKit from the bottom.
                layers.push_back({pid, windowNumber,
                                  QRect(qRound(r.origin.x), qRound(height - CGRectGetMaxY(r)),
                                        qRound(r.size.width), qRound(r.size.height)),
                                  currentOrder});
            }
            for (App app : apps) {
                auto &window = result[index(app)];
                window.pid = pids[index(app)];
                if (!window.pid) continue;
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
                if (!window.id) continue;
                window.covered = !window.focused && now < observer->lowerUntil;
                QRegion exposed(window.bounds);
                size_t deepestBlockerOrder = 0;
                bool hasBlocker = false;
                for (size_t i = 0; i < targetIdx; ++i) {
                    const auto &layer = layers[i];
                    if (layer.owner == window.pid || !layer.bounds.intersects(window.bounds)) continue;
                    window.covered = true;
                    exposed -= layer.bounds;
                    // Larger order index means closer to target (deeper among windows above target).
                    // If our overlay sits above even the lowest blocker, it is covering another app.
                    if (!hasBlocker || layer.order > deepestBlockerOrder) {
                        deepestBlockerOrder = layer.order;
                        hasBlocker = true;
                    }
                }
                window.occluded = hasBlocker && exposed.isEmpty();
                if (hasBlocker && !window.occluded) {
                    for (const auto &panel : panels) {
                        if (panel.targetId != window.id) continue;
                        if (panel.level > 0 || panel.order < deepestBlockerOrder) {
                            window.misplaced = true;
                            break;
                        }
                    }
                }
            }
            return result;
        }
    }
};
}

std::unique_ptr<Monitor> monitor(Notify notify)
{
    return std::make_unique<MacMonitor>(std::move(notify));
}
} // namespace boot
