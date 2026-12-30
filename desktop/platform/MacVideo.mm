// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/AppKit.h>
#import <AVFoundation/AVFoundation.h>
#import <QuartzCore/QuartzCore.h>

#include "../platform.h"
#include <QTimer>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
// AVPlayerLooper requires a positive duration. Reject audio-only and unreadable
// files on the same path for both thumbnail generation and playback.
void inspectVideo(AVURLAsset *asset, void (^completion)(double, AVAssetTrack *))
{
    [asset loadValuesAsynchronouslyForKeys:@[@"duration", @"playable"] completionHandler:^{
        if ([asset statusOfValueForKey:@"duration" error:nullptr] != AVKeyValueStatusLoaded
            || [asset statusOfValueForKey:@"playable" error:nullptr] != AVKeyValueStatusLoaded
            || !asset.playable) {
            completion(0, nil);
            return;
        }
        const double duration = CMTimeGetSeconds(asset.duration);
        if (!std::isfinite(duration) || duration <= 0) {
            completion(0, nil);
            return;
        }
        [asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *) {
            AVAssetTrack *track = tracks.firstObject;
            completion(track ? duration : 0, track);
        }];
    }];
}

// Build a zero-copy video-only composition so CoreMedia never spawns audio decoders,
// AudioDSP, or CoreAudio IO threads for permanently silent loop/preview surfaces.
AVPlayerItem *makeVideoOnlyItem(AVURLAsset *asset, AVAssetTrack *videoTrack, double &durationOut)
{
    if (videoTrack) {
        AVMutableComposition *composition = [AVMutableComposition composition];
        AVMutableCompositionTrack *target = [composition addMutableTrackWithMediaType:AVMediaTypeVideo
                                                                     preferredTrackID:kCMPersistentTrackID_Invalid];
        if (target) {
            CMTimeRange range = videoTrack.timeRange;
            if (!CMTIMERANGE_IS_VALID(range) || !CMTIME_IS_NUMERIC(range.start)
                || !CMTIME_IS_NUMERIC(range.duration) || CMTimeGetSeconds(range.duration) <= 0)
                range = CMTimeRangeMake(kCMTimeZero, asset.duration);
            NSError *error = nil;
            if ([target insertTimeRange:range ofTrack:videoTrack atTime:kCMTimeZero error:&error] && !error) {
                target.preferredTransform = videoTrack.preferredTransform;
                const double compDuration = CMTimeGetSeconds(composition.duration);
                if (std::isfinite(compDuration) && compDuration > 0) {
                    durationOut = compDuration;
                    return [AVPlayerItem playerItemWithAsset:composition];
                }
            }
        }
    }
    AVPlayerItem *fallback = [AVPlayerItem playerItemWithAsset:asset];
    for (AVPlayerItemTrack *itemTrack in fallback.tracks) {
        if ([itemTrack.assetTrack.mediaType isEqualToString:AVMediaTypeAudio])
            itemTrack.enabled = NO;
    }
    return fallback;
}
}

@interface BootMediaSession : NSObject {
@public
    boot::Callbacks callbacks;
    AVQueuePlayer *player;
    AVPlayerLayer *video;
    double duration;
    bool ready;
@private
    AVURLAsset *asset;
    AVPlayerLooper *looper;
    bool playing;
    bool priming;
    bool finished;
    bool closed;
}
- (void)load:(NSURL *)url loop:(BOOL)loop silent:(BOOL)silent;
- (void)updateStatus;
- (void)fail;
- (void)itemFinished:(NSNotification *)notification;
- (void)setPlaying:(BOOL)requested;
- (void)skip:(id)sender;
- (void)close;
@end

@implementation BootMediaSession
- (instancetype)init
{
    self = [super init];
    if (!self) return nil;
    player = [AVQueuePlayer new];
    player.volume = 0;
    player.muted = YES;
    video = [AVPlayerLayer playerLayerWithPlayer:player];
    video.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
    [player addObserver:self forKeyPath:@"status" options:0 context:nullptr];
    [player addObserver:self forKeyPath:@"currentItem.status" options:0 context:nullptr];
    [video addObserver:self forKeyPath:@"readyForDisplay" options:0 context:nullptr];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(itemFinished:)
                                              name:AVPlayerItemFailedToPlayToEndTimeNotification object:nil];
    return self;
}

- (void)load:(NSURL *)url loop:(BOOL)loop silent:(BOOL)silent
{
    asset = [AVURLAsset URLAssetWithURL:url options:nil];
    if (silent) player.muted = YES;
    __weak BootMediaSession *weakSelf = self;
    inspectVideo(asset, ^(double seconds, AVAssetTrack *videoTrack) {
        dispatch_async(dispatch_get_main_queue(), ^{
            BootMediaSession *session = weakSelf;
            if (!session || session->closed || session->finished) return;
            if (seconds <= 0) {
                [session fail];
                return;
            }
            session->duration = seconds;
            AVPlayerItem *item = silent
                ? makeVideoOnlyItem(session->asset, videoTrack, session->duration)
                : [AVPlayerItem playerItemWithAsset:session->asset];
            if (loop) {
                session->looper = [AVPlayerLooper playerLooperWithPlayer:session->player templateItem:item];
                [session->looper addObserver:session forKeyPath:@"status" options:0 context:nullptr];
            } else {
                session->player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
                [NSNotificationCenter.defaultCenter addObserver:session selector:@selector(itemFinished:)
                                                          name:AVPlayerItemDidPlayToEndTimeNotification object:item];
                [session->player insertItem:item afterItem:nil];
            }
            [session updateStatus];
        });
    });
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 15 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        BootMediaSession *session = weakSelf;
        if (session && !session->ready) [session fail];
    });
}

- (void)observeValueForKeyPath:(NSString *)keyPath ofObject:(id)object
                        change:(NSDictionary *)change context:(void *)context
{
    __weak BootMediaSession *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf updateStatus]; });
}

- (void)updateStatus
{
    if (closed || finished) return;
    if (player.status == AVPlayerStatusFailed || player.currentItem.status == AVPlayerItemStatusFailed
        || looper.status == AVPlayerLooperStatusFailed) {
        [self fail];
        return;
    }
    if (ready || player.status != AVPlayerStatusReadyToPlay
        || player.currentItem.status != AVPlayerItemStatusReadyToPlay) return;
    if (!video.readyForDisplay) {
        // Paused backgrounds and the next clip must expose a first frame
        // without first starting the playback clock or playing any audio.
        if (!priming && player.rate == 0) {
            priming = true;
            [player prerollAtRate:1 completionHandler:nil];
        }
        return;
    }
    ready = true;
    if (playing) [player play];
    if (callbacks.ready) callbacks.ready();
}

- (void)fail
{
    if (closed || finished) return;
    finished = true;
    [player pause];
    if (callbacks.failed) callbacks.failed();
}

- (void)itemFinished:(NSNotification *)notification
{
    __weak BootMediaSession *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        BootMediaSession *session = weakSelf;
        if (!session || session->closed || session->finished) return;
        if ([notification.name isEqual:AVPlayerItemFailedToPlayToEndTimeNotification]) {
            if (notification.object == session->player.currentItem
                || [session->looper.loopingPlayerItems containsObject:notification.object]) [session fail];
            return;
        }
        session->finished = true;
        if (session->callbacks.ended) session->callbacks.ended();
    });
}

- (void)skip:(id)sender
{
    __weak BootMediaSession *weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        BootMediaSession *session = weakSelf;
        if (session && !session->closed && !session->finished && session->callbacks.skip)
            session->callbacks.skip();
    });
}

- (void)setPlaying:(BOOL)requested
{
    if (playing == requested || closed || finished) return;
    playing = requested;
    if (!ready) return;
    if (playing) [player play];
    else [player pause];
}

- (void)close
{
    closed = true;
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [player removeObserver:self forKeyPath:@"status"];
    [player removeObserver:self forKeyPath:@"currentItem.status"];
    [video removeObserver:self forKeyPath:@"readyForDisplay"];
    [looper removeObserver:self forKeyPath:@"status"];
    [player cancelPendingPrerolls];
    [player pause];
    [looper disableLooping];
    looper = nil;
    video.player = nil;
    [player removeAllItems];
    [asset cancelLoading];
}
@end

namespace boot {
namespace {
NSPanel *overlayPanel()
{
    NSPanel *panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 320, 200)
        styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
        backing:NSBackingStoreBuffered defer:NO];
    panel.releasedWhenClosed = NO;
    panel.hidesOnDeactivate = NO;
    panel.level = NSNormalWindowLevel;
    panel.animationBehavior = NSWindowAnimationBehaviorNone;
    panel.opaque = NO;
    panel.backgroundColor = NSColor.clearColor;
    panel.hasShadow = NO;
    panel.ignoresMouseEvents = YES;
    // Do not set MoveToActiveSpace: switching Spaces to another app (e.g. IDEA) would otherwise
    // drag the overlay into that Space before visibility updates hide it.
    panel.collectionBehavior = NSWindowCollectionBehaviorTransient
        | NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorIgnoresCycle;
    return panel;
}

// Keep the video and its separate controls inside the exposed part of the
// target even if WindowServer has not yet applied the requested stacking order.
void applyClip(NSView *content, const QRegion &clip)
{
    if (!content) return;
    CAShapeLayer *mask = nil;
    if (!clip.isEmpty()) {
        CGMutablePathRef path = CGPathCreateMutable();
        for (const QRect &rect : clip) CGPathAddRect(path, nullptr, rect.toCGRect());
        mask = [CAShapeLayer layer];
        mask.frame = content.bounds;
        mask.path = path;
        CGPathRelease(path);
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    content.layer.mask = mask;
    [CATransaction commit];
}

class MacSurface final : public Surface {
    BootMediaSession *session = [BootMediaSession new];
    NSPanel *overlay = nil;
    NSPanel *controls = nil;
    NSButton *skip = nil;
    NSTextField *outline = nil;
    NSTextField *fill = nil;
    NSView *view = nil;
    const bool loopOverlay;
    QTimer orderGuard;
    NSArray<NSNumber *> *lastOrder = nil;
    Window target;
    bool followingMove = false;
    bool visible = false;
    bool playRequested = false;
    bool interactive = false;
    QString caption;
    double captionWidth = 0.6;

    void createControls()
    {
        controls = overlayPanel();
        if (overlay.identifier) controls.identifier = overlay.identifier;
        [controls setFrame:overlay.frame display:NO];
        controls.contentView.wantsLayer = YES;
        applyClip(controls.contentView, target.clip);
        skip = [NSButton buttonWithTitle:@"跳过 ›" target:session action:@selector(skip:)];
        skip.bordered = NO;
        skip.wantsLayer = YES;
        skip.layer.cornerRadius = 14;
        skip.layer.backgroundColor = [NSColor colorWithWhite:0 alpha:0.45].CGColor;
        skip.layer.borderColor = [NSColor colorWithWhite:1 alpha:0.35].CGColor;
        skip.layer.borderWidth = 1;
        skip.attributedTitle = [[NSAttributedString alloc] initWithString:skip.title attributes:@{
            NSFontAttributeName: [NSFont systemFontOfSize:13 weight:NSFontWeightMedium],
            NSForegroundColorAttributeName: NSColor.whiteColor
        }];
        skip.frame = NSMakeRect(controls.frame.size.width - 90, controls.frame.size.height - 72, 72, 28);
        skip.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin;
        [controls.contentView addSubview:skip];
        outline = [NSTextField labelWithString:@""];
        fill = [NSTextField labelWithString:@""];
        [controls.contentView addSubview:outline];
        [controls.contentView addSubview:fill];
    }

    void layoutCaption()
    {
        if (caption.isEmpty()) return;
        const NSSize size = controls.contentView.bounds.size;
        const CGFloat points = std::max(18.0, std::min(size.width * captionWidth / 15.5, size.height * 0.09));
        NSFont *font = [NSFont fontWithName:@"BodoniSvtyTwoITCTT-BookIta" size:points];
        if (!font) {
            NSFont *fallback = [NSFont fontWithName:@"Georgia" size:points];
            if (!fallback) fallback = [NSFont systemFontOfSize:points];
            font = [NSFontManager.sharedFontManager convertFont:fallback toHaveTrait:NSItalicFontMask];
        }
        NSMutableParagraphStyle *style = [NSMutableParagraphStyle new];
        style.alignment = NSTextAlignmentCenter;
        NSShadow *shadow = [NSShadow new];
        shadow.shadowColor = [NSColor colorWithWhite:0 alpha:0.75];
        shadow.shadowBlurRadius = points * 0.25;
        shadow.shadowOffset = NSZeroSize;
        NSString *text = caption.toNSString();
        outline.attributedStringValue = [[NSAttributedString alloc] initWithString:text attributes:@{
            NSFontAttributeName: font, NSParagraphStyleAttributeName: style,
            NSForegroundColorAttributeName: NSColor.clearColor, NSStrokeWidthAttributeName: @5,
            NSStrokeColorAttributeName: [NSColor colorWithWhite:0 alpha:0.9], NSShadowAttributeName: shadow
        }];
        fill.attributedStringValue = [[NSAttributedString alloc] initWithString:text attributes:@{
            NSFontAttributeName: font, NSParagraphStyleAttributeName: style,
            NSForegroundColorAttributeName: NSColor.whiteColor
        }];
        [fill sizeToFit];
        const CGFloat h = fill.frame.size.height + 12;
        fill.frame = NSMakeRect(20, size.height * 0.15 - h / 2, size.width - 40, h);
        outline.frame = fill.frame;
    }

    void updateControls()
    {
        if (!controls) return;
        const bool needed = overlay.visible && (interactive || !caption.isEmpty());
        if (needed && !controls.parentWindow) [overlay addChildWindow:controls ordered:NSWindowAbove];
        if (!needed && controls.parentWindow) {
            [overlay removeChildWindow:controls];
            [controls orderOut:nil];
        }
    }

    bool canRaiseLoop() const
    {
        return loopOverlay && target.foregroundRevision && target.clip.isEmpty()
            && (target.focused ? NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == target.pid
                               : overlay.visible)
            && NSEqualRects(overlay.frame, target.bounds.toCGRect())
            && NSPointInRect(NSEvent.mouseLocation, target.bounds.toCGRect());
    }

    void lowerLoop()
    {
        orderGuard.stop();
        lastOrder = nil;
        overlay.level = NSNormalWindowLevel;
    }

    void alignFrame(const QRect &bounds)
    {
        const NSRect frame = bounds.toCGRect();
        if (NSEqualSizes(overlay.frame.size, frame.size)) {
            [overlay setFrameOrigin:frame.origin];
            if (controls && !controls.parentWindow) [controls setFrameOrigin:frame.origin];
            return;
        }
        [overlay setFrame:frame display:YES];
        [controls setFrame:frame display:YES];
        layoutCaption();
    }

    void present(bool reorder = false)
    {
        if (!overlay) {
            view.hidden = !visible || !session->ready;
            return;
        }
        const bool allowed = visible && target.id && !target.occluded && session->ready
            && (!overlay.visible || overlay.onActiveSpace);
        const bool wantsRaise = allowed && canRaiseLoop();
        if (allowed && overlay.visible && !reorder && wantsRaise == (overlay.level == raisedLoopLevel)) return;
        // The target can move, disappear or become covered while the video loads.
        const bool raise = wantsRaise && isForegroundTarget(target);
        const QRect checked = allowed && !raise ? verifiedOverlayBounds(target) : QRect{};
        // The order guard can run between mouse events. An already visible loop
        // may follow a newer, unobstructed origin without losing its video frame.
        const bool translated = loopOverlay && overlay.visible && !checked.isEmpty()
            && checked != target.bounds && checked.size() == target.bounds.size() && target.clip.isEmpty();
        const bool safe = raise || translated || (!checked.isEmpty() && checked == target.bounds);
        const bool lowering = overlay.level == raisedLoopLevel && (!raise || !overlay.visible);
        // A level change puts the panel at the front of the new level. Keep its
        // frame on screen only when the entire target was just verified clear.
        if (overlay.visible && !safe) [overlay orderOut:nil];
        if (lowering) {
            lowerLoop();
            reorder = true;
        }
        if (translated) {
            followingMove = true;
            target.foregroundRevision = 0;
            target.bounds = checked;
            alignFrame(checked);
        }
        if (safe && overlay.level == NSNormalWindowLevel) {
            if (!overlay.visible || reorder)
                [overlay orderWindow:NSWindowAbove relativeTo:static_cast<NSInteger>(target.id)];
            // Keep a click-through loop above its own window across repeated clicks.
            if (raise && overlay.visible && overlay.onActiveSpace && canRaiseLoop()) {
                overlay.level = raisedLoopLevel;
                lastOrder = [NSWindow windowNumbersWithOptions:NSWindowNumberListAllApplications];
                orderGuard.start();
            }
        }
        updateControls();
        [session setPlaying:playRequested && overlay.visible];
    }

public:
    MacSurface(const QString &file, bool loop, Callbacks callbacks, QWidget *host)
        : loopOverlay(loop && !host)
    {
        session->callbacks = std::move(callbacks);
        if (loopOverlay) {
            // Same-app dialogs can appear without a workspace activation.
            orderGuard.setInterval(50);
            QObject::connect(&orderGuard, &QTimer::timeout, &orderGuard, [this] {
                if (!overlay.visible) {
                    lowerLoop();
                    return;
                }
                // An adjacent window can move over the target without changing
                // its window number or order. Check until a fresh snapshot
                // confirms the focused target is first again.
                if (target.checkOverlap || !target.focused) {
                    present(true);
                    return;
                }
                NSArray<NSNumber *> *order = [NSWindow windowNumbersWithOptions:NSWindowNumberListAllApplications];
                if (lastOrder && overlay.onActiveSpace && canRaiseLoop() && [order isEqualToArray:lastOrder])
                    return;
                target.checkOverlap = true;
                lastOrder = order;
                present(true);
            });
        }
        NSView *container;
        if (host) {
            container = (__bridge NSView *)reinterpret_cast<void *>(host->winId());
            session->player.muted = YES;
            session->video.videoGravity = AVLayerVideoGravityResizeAspect;
        } else {
            overlay = overlayPanel();
            container = overlay.contentView;
            session->video.videoGravity = AVLayerVideoGravityResizeAspectFill;
        }
        view = [[NSView alloc] initWithFrame:container.bounds];
        view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        view.wantsLayer = YES;
        view.layer.cornerRadius = host ? 15 : 17;
        if (host) view.layer.cornerCurve = kCACornerCurveContinuous;
        view.layer.masksToBounds = YES;
        session->video.frame = view.bounds;
        [view.layer addSublayer:session->video];
        view.hidden = host != nullptr;
        [container addSubview:view];
        const BOOL silent = loop || host != nullptr;
        [session load:[NSURL fileURLWithPath:file.toNSString()] loop:loop silent:silent];
    }

    ~MacSurface() override
    {
        orderGuard.stop();
        [session close];
        if (controls.parentWindow) [overlay removeChildWindow:controls];
        [controls close];
        [overlay close];
        [view removeFromSuperview];
    }

    void place(const Window &window) override
    {
        if (!overlay) return;
        const bool sameTarget = window.id && target.id == window.id && target.pid == window.pid;
        const bool frameChanged = window.id && (target.bounds != window.bounds
            || !NSEqualRects(overlay.frame, window.bounds.toCGRect()));
        // A held button alone is a click. Once movement starts, identical
        // intermediate samples must not raise the panel again before mouse-up.
        followingMove = sameTarget && (frameChanged || (followingMove && window.dragging));
        bool reorder = window.misplaced || (window.focused && !target.focused);
        if (overlay.level == raisedLoopLevel && (!sameTarget || frameChanged || !window.clip.isEmpty())) {
            if (overlay.visible && (!sameTarget || !window.clip.isEmpty() || !overlay.onActiveSpace))
                [overlay orderOut:nil];
            lowerLoop();
            reorder = true;
        }
        if (window.id && !sameTarget) {
            if (overlay.visible) {
                [overlay orderOut:nil];
                updateControls();
            }
            NSString *ident = [NSString stringWithFormat:@"boot-overlay-%llu",
                               static_cast<unsigned long long>(window.id)];
            overlay.identifier = ident;
            if (controls) controls.identifier = ident;
        }
        if (frameChanged) alignFrame(window.bounds);
        if (target.clip != window.clip || (!window.clip.isEmpty() && target.bounds.size() != window.bounds.size())) {
            applyClip(view, window.clip);
            applyClip(controls.contentView, window.clip);
        }
        target = window;
        if (followingMove) target.foregroundRevision = 0;
        present(reorder);
    }

    void show(bool requested) override
    {
        // place() already reconciled a visible overlay with this snapshot.
        if (visible == requested && (overlay || !requested || !view.hidden)) return;
        visible = requested;
        present();
    }

    void setOpacity(double opacity) override
    {
        if (overlay) overlay.alphaValue = std::clamp(opacity, 0.0, 1.0);
        else view.alphaValue = std::clamp(opacity, 0.0, 1.0);
    }

    void setVolume(double volume) override
    {
        if (!overlay) return;
        const float clamped = static_cast<float>(std::clamp(volume, 0.0, 1.0));
        session->player.volume = clamped;
        session->player.muted = clamped <= 0.0f;
    }

    void setPlaying(bool playing) override
    {
        // Do not start the intro's audio before the panel passes its visibility check.
        playRequested = playing;
        [session setPlaying:playing && (!overlay || overlay.visible)];
    }

    void setInteractive(bool intro) override
    {
        if (!overlay || interactive == intro) return;
        interactive = intro;
        if (intro && !controls) createControls();
        skip.hidden = !intro;
        overlay.ignoresMouseEvents = !intro;
        controls.ignoresMouseEvents = !intro;
        view.layer.backgroundColor = (intro ? NSColor.blackColor : NSColor.clearColor).CGColor;
        updateControls();
    }

    void subtitle(const QString &text, double alpha, double widthRatio) override
    {
        if (!overlay || (text.isEmpty() && caption.isEmpty())) return;
        if (!controls) {
            createControls();
            skip.hidden = !interactive;
        }
        if (text != caption || widthRatio != captionWidth) {
            caption = text;
            captionWidth = widthRatio;
            layoutCaption();
            updateControls();
        }
        const double value = text.isEmpty() ? 0 : std::clamp(alpha, 0.0, 1.0);
        if (fill.alphaValue != value) {
            outline.alphaValue = value;
            fill.alphaValue = value;
        }
    }

    double seconds() const override
    {
        const double seconds = CMTimeGetSeconds(session->player.currentTime);
        return std::isfinite(seconds) ? seconds : 0;
    }

    double duration() const override { return session->duration; }
};
}

std::unique_ptr<Surface> openVideo(const QString &file, bool loop, Callbacks callbacks, QWidget *host)
{
    return std::make_unique<MacSurface>(file, loop, std::move(callbacks), host);
}

QImage poster(const QString &file, QSize maximumSize)
{
    @autoreleasepool {
        if (maximumSize.isEmpty()) return {};
        AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:file.toNSString()] options:nil];
        AVAssetImageGenerator *generator = [AVAssetImageGenerator assetImageGeneratorWithAsset:asset];
        generator.appliesPreferredTrackTransform = YES;
        generator.maximumSize = CGSizeMake(maximumSize.width(), maximumSize.height());
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        __block QImage result;
        inspectVideo(asset, ^(double duration, AVAssetTrack *) {
            if (duration <= 0) {
                dispatch_semaphore_signal(done);
                return;
            }
            CMTime time = CMTimeMakeWithSeconds(std::min(1.0, duration * 0.1), 600);
            [generator generateCGImageAsynchronouslyForTime:time completionHandler:^(CGImageRef image, CMTime, NSError *) {
                if (image) {
                    const int w = static_cast<int>(CGImageGetWidth(image));
                    const int h = static_cast<int>(CGImageGetHeight(image));
                    QImage pixels(w, h, QImage::Format_ARGB32_Premultiplied);
                    CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
                    CGContextRef ctx = pixels.isNull() ? nullptr : CGBitmapContextCreate(
                        pixels.bits(), w, h, 8, pixels.bytesPerLine(), rgb,
                        kCGBitmapByteOrder32Host | kCGImageAlphaPremultipliedFirst);
                    CGColorSpaceRelease(rgb);
                    if (ctx) {
                        CGContextSetBlendMode(ctx, kCGBlendModeCopy);
                        CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), image);
                        CGContextRelease(ctx);
                        result = std::move(pixels);
                    }
                }
                dispatch_semaphore_signal(done);
            }];
        });
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 8 * NSEC_PER_SEC)) != 0) {
            [asset cancelLoading];
            [generator cancelAllCGImageGeneration];
            return {};
        }
        return result;
    }
}
} // namespace boot
