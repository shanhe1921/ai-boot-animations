// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

#include "../GlassPane.h"
#include <QImage>
#include <QShowEvent>
#include <QTimer>
#include <utility>

// This layer lives inside the Qt content view. It never owns input or focus.
@interface BootBackdrop : NSView
@end
@implementation BootBackdrop
- (BOOL)isFlipped { return YES; }
- (NSView *)hitTest:(NSPoint)point { return nil; }
@end

namespace {
NSColor *toNSColor(const QColor &color) {
    if (color.alpha() <= 0) return nil;
    return [NSColor colorWithSRGBRed:color.redF()
                               green:color.greenF()
                                blue:color.blueF()
                               alpha:color.alphaF()];
}
} // namespace

namespace boot {
bool settingsMotionAllowed() {
    return !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceMotion;
}

void GlassPane::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if (materialInstalled_) {
        if (syncGlass_) syncGlass_();
        return;
    }
    if (!window()->windowHandle()) return;
    NSView *root = (__bridge NSView *)reinterpret_cast<void *>(window()->winId());
    NSWindow *host = root.window;
    if (!host || root != host.contentView) return;
    if ((host.styleMask & NSWindowStyleMaskTitled) && window()->windowModality() != Qt::WindowModal) {
        host.styleMask |= NSWindowStyleMaskFullSizeContentView;
        host.titlebarAppearsTransparent = YES;
        host.titleVisibility = NSWindowTitleHidden;
    } else {
        host.titleVisibility = NSWindowTitleHidden;
    }
    // Qt 6.11's raster view keeps its backing store in a content sublayer.
    // Without that separation, a background NSView could cover the controls.
    if (!root.layer.sublayers.count || root.layer.contents) return;
    BootBackdrop *material = [[BootBackdrop alloc] initWithFrame:root.bounds];
    material.wantsLayer = YES;
    material.accessibilityElement = NO;
    material.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    NSVisualEffectView *blur = [[NSVisualEffectView alloc] initWithFrame:material.bounds];
    blur.material = (style_ == GlassStyle::Frosted || window()->windowModality() == Qt::WindowModal)
        ? NSVisualEffectMaterialSheet : NSVisualEffectMaterialUnderWindowBackground;
    blur.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    // Keep soft vibrancy alive when inactive instead of snapping to a flat opaque gray.
    blur.state = NSVisualEffectStateActive;
    blur.autoresizingMask = material.autoresizingMask;
    [material addSubview:blur];
    // AppKit draws the top-down Qt raster upright inside the flipped backdrop.
    // Keep it below the glass so the lenses sample the ambient glow and the live blur.
    NSImageView *artwork = [[NSImageView alloc] initWithFrame:material.bounds];
    artwork.autoresizingMask = material.autoresizingMask;
    artwork.imageScaling = NSImageScaleAxesIndependently;
    artwork.imageFrameStyle = NSImageFrameNone;
    artwork.animates = NO;
    artwork.accessibilityElement = NO;
    [material addSubview:artwork];
    syncBackdrop_ = [artwork](const QImage &image) {
        CGImageRef pixels = image.isNull() ? nullptr : image.toCGImage();
        if (!pixels) {
            artwork.image = nil;
            return;
        }
        artwork.image = [[NSImage alloc] initWithCGImage:pixels size:NSMakeSize(image.width(), image.height())];
        CGImageRelease(pixels);
    };
    host.opaque = NO;
    host.backgroundColor = NSColor.clearColor;
    [root addSubview:material];
    material.layer.zPosition = -1;

    materialInstalled_ = true;
#if __has_include(<AppKit/NSGlassEffectView.h>)
    if (@available(macOS 26.0, *)) {
        nativeGlass_ = true;
        NSGlassEffectContainerView *group = [[NSGlassEffectContainerView alloc] initWithFrame:material.bounds];
        group.autoresizingMask = material.autoresizingMask;
        group.spacing = style_ == GlassStyle::Crystal ? 8.0 : 4.0;
        BootBackdrop *content = [[BootBackdrop alloc] initWithFrame:group.bounds];
        content.autoresizingMask = material.autoresizingMask;
        group.contentView = content;
        [material addSubview:group];
        NSMutableArray<NSGlassEffectView *> *lenses = [NSMutableArray array];
        // Follow Apple HIG: use Regular glass for interactive text controls so lensing and clarity stay balanced.
        const NSGlassEffectViewStyle glassMode = NSGlassEffectViewStyleRegular;
        for (const auto &target : std::as_const(controls_)) {
            NSGlassEffectView *lens = [[NSGlassEffectView alloc] initWithFrame:NSZeroRect];
            lens.style = glassMode;
            [content addSubview:lens];
            [lenses addObject:lens];
            for (auto *w = target.data(); w && w != window(); w = w->parentWidget())
                w->installEventFilter(this);
        }
        window()->installEventFilter(this);
        syncGlass_ = [this, lenses, content, glassMode] {
            if (!window() || window()->size().isEmpty()) return;
            const CGFloat sx = NSWidth(content.bounds) / window()->width();
            const CGFloat sy = NSHeight(content.bounds) / window()->height();
            const auto colors = themeColors(currentThemePalette(), style_, dark_);
            NSColor *regularTint = toNSColor(colors.nativeGlassTint);
            NSColor *primaryTint = toNSColor(colors.nativePrimaryTint);
            const bool frosted = style_ == GlassStyle::Frosted;
            const bool active = window()->isActiveWindow();
            [CATransaction begin];
            [CATransaction setDisableActions:YES];
            for (qsizetype i = 0; i < controls_.size(); ++i) {
                const auto *w = controls_.at(i).data();
                NSGlassEffectView *lens = lenses[NSUInteger(i)];
                lens.hidden = !w || !w->isVisibleTo(window()) || w->size().isEmpty()
                    || !translucent_ || highContrast_ || !active;
                if (lens.hidden) continue;
                const auto pos = w->mapTo(window(), QPoint());
                CGFloat x = pos.x() * sx;
                CGFloat y = pos.y() * sy;
                CGFloat width = w->width() * sx;
                CGFloat height = w->height() * sy;
                qreal hover = 0;
                if (const auto *scope = dynamic_cast<const ScopeBar *>(w)) {
                    // Track the live sliding selected bubble rather than freezing the whole trough in glass.
                    const QRectF thumb = scope->activeLensRect();
                    if (thumb.isEmpty()) {
                        lens.hidden = YES;
                        continue;
                    }
                    x = (pos.x() + thumb.left()) * sx;
                    y = (pos.y() + thumb.top()) * sy;
                    width = thumb.width() * sx;
                    height = thumb.height() * sy;
                } else if (const auto *button = dynamic_cast<const GlassButton *>(w)) {
                    const qreal press = button->pressProgress();
                    hover = button->hoverProgress();
                    const QPointF mag = button->magneticOffset();
                    // Keep button glass aligned with Qt's inset pill (2.0pt X, 1.5pt Y) + magnetic pull.
                    x = (pos.x() + 2.0 + mag.x()) * sx;
                    y = (pos.y() + 1.5 + mag.y()) * sy;
                    width = qMax(0.0, w->width() - 4.0) * sx;
                    height = qMax(0.0, w->height() - 3.0) * sy;
                    if (press > 0.0001) {
                        const CGFloat scaleX = 1.0 - (frosted ? 0.016 : 0.020) * press;
                        const CGFloat scaleY = 1.0 - (frosted ? 0.022 : 0.028) * press;
                        const CGFloat nextWidth = width * scaleX;
                        const CGFloat nextHeight = height * scaleY;
                        x += (width - nextWidth) * 0.5;
                        y += (height - nextHeight) * 0.5;
                        width = nextWidth;
                        height = nextHeight;
                    }
                }
                lens.frame = NSMakeRect(x, y, width, height);
                lens.cornerRadius = height * 0.5;
                lens.style = glassMode;
                if (w->objectName() == "primary") {
                    if (hover > 0.01) {
                        QColor lifted = colors.nativePrimaryTint.lighter(100 + qRound(8 * hover));
                        lifted.setAlpha(qMin(255, colors.nativePrimaryTint.alpha() + qRound(14 * hover)));
                        lens.tintColor = toNSColor(lifted);
                    } else {
                        lens.tintColor = primaryTint;
                    }
                } else {
                    // Leave regular glass tint nil so AppKit preserves crystal clarity & dynamic refraction.
                    lens.tintColor = regularTint;
                }
                lens.alphaValue = w->isEnabled() ? 1.0 : 0.58;
            }
            [CATransaction commit];
        };
        syncGlass_();
    }
#endif

    QPointer<GlassPane> pane(this);
    auto applyPreferences = ^(NSNotification *) {
        if (!pane) return;
        pane->translucent_ = !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceTransparency
            && !NSWorkspace.sharedWorkspace.accessibilityDisplayShouldIncreaseContrast;
        material.hidden = !pane->translucent_;
        pane->updateTheme();
    };
    applyPreferences(nil);
    NSNotificationCenter *center = NSWorkspace.sharedWorkspace.notificationCenter;
    id token = [center addObserverForName:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification
                                   object:nil queue:NSOperationQueue.mainQueue usingBlock:applyPreferences];
    connect(this, &QObject::destroyed, [center, token, material] {
        [center removeObserver:token];
        [material removeFromSuperview];
    });
}

bool GlassPane::eventFilter(QObject *object, QEvent *event) {
    const auto type = event->type();
    if (object == window() && (type == QEvent::ActivationChange ||
                               type == QEvent::WindowActivate ||
                               type == QEvent::WindowDeactivate)) {
        if (syncGlass_) syncGlass_();
        for (const auto &entry : std::as_const(controls_)) {
            if (entry) entry->update();
        }
    } else if (syncGlass_ && !layoutQueued_ && (type == QEvent::Resize || type == QEvent::Move ||
                                                type == QEvent::Show || type == QEvent::Hide ||
                                                type == QEvent::EnabledChange)) {
        layoutQueued_ = true;
        QTimer::singleShot(0, this, [this] {
            layoutQueued_ = false;
            syncGlass_();
        });
    }
    return QWidget::eventFilter(object, event);
}
} // namespace boot
