// SPDX-License-Identifier: GPL-3.0-only
#include "GlassPane.h"
#include <QAbstractButton>
#include <QAccessibilityHints>
#include <QApplication>
#include <QButtonGroup>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHoverEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPainterPath>
#include <QPixmap>
#include <QResizeEvent>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionButton>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace boot {
bool Spring::step(qreal dt, qreal precision) {
    if (settled(precision)) {
        value = target;
        velocity = 0.0;
        return false;
    }
    // Two semi-implicit substeps guarantee stability even at high stiffness.
    const qreal sub = dt * 0.5;
    for (int i = 0; i < 2; ++i) {
        const qreal force = (target - value) * stiffness - velocity * damping;
        velocity += force * sub;
        value += velocity * sub;
    }
    if (settled(precision)) {
        value = target;
        velocity = 0.0;
        return false;
    }
    return true;
}

bool Spring::settled(qreal precision) const {
    return std::abs(target - value) <= precision && std::abs(velocity) <= precision * 6.0;
}

namespace {
ThemePalette gThemePalette = ThemePalette::Aurora;
QList<QPointer<GlassPane>> gActivePanes;

// Demand-driven shared spring ticker: runs at up to ~120Hz while animating, 0% CPU when idle.
class SpringClock final : public QObject {
public:
    using Tick = std::function<bool(qreal)>;

    static SpringClock *instance(bool create = true) {
        static QPointer<SpringClock> clock;
        if (create && !clock && QCoreApplication::instance())
            clock = new SpringClock(QCoreApplication::instance());
        return clock.data();
    }

    void add(QObject *owner, Tick tick) {
        if (!owner) return;
        for (auto &entry : entries_) {
            if (entry.owner.data() == owner) {
                entry.tick = std::move(tick);
                ensureRunning();
                return;
            }
        }
        entries_.append({QPointer<QObject>(owner), std::move(tick)});
        ensureRunning();
    }

    void remove(const QObject *owner) {
        for (qsizetype i = entries_.size() - 1; i >= 0; --i) {
            if (!entries_.at(i).owner || entries_.at(i).owner.data() == owner)
                entries_.removeAt(i);
        }
        if (entries_.isEmpty()) timer_.stop();
    }

private:
    struct Entry {
        QPointer<QObject> owner;
        Tick tick;
    };

    explicit SpringClock(QObject *parent) : QObject(parent) {
        timer_.setTimerType(Qt::PreciseTimer);
        timer_.setInterval(8);
        connect(&timer_, &QTimer::timeout, this, [this] { stepAll(); });
    }

    void ensureRunning() {
        if (timer_.isActive()) return;
        elapsed_.restart();
        timer_.start();
    }

    void stepAll() {
        const qreal dt = std::clamp(elapsed_.restart() / 1000.0, 0.004, 0.032);
        // Copy pointers/callbacks defensively in case a tick triggers destruction.
        const auto snapshot = entries_;
        QList<QPointer<QObject>> finished;
        for (const auto &entry : snapshot) {
            if (!entry.owner) {
                finished.append(entry.owner);
                continue;
            }
            if (!entry.tick(dt)) finished.append(entry.owner);
        }
        for (qsizetype i = entries_.size() - 1; i >= 0; --i) {
            const auto &owner = entries_.at(i).owner;
            if (!owner) {
                entries_.removeAt(i);
                continue;
            }
            for (const auto &done : finished) {
                if (done.data() == owner.data()) {
                    entries_.removeAt(i);
                    break;
                }
            }
        }
        if (entries_.isEmpty()) timer_.stop();
    }

    QTimer timer_;
    QElapsedTimer elapsed_;
    QList<Entry> entries_;
};

QColor withAlpha(QColor color, int alpha) {
    color.setAlpha(std::clamp(alpha, 0, 255));
    return color;
}

QColor scaleAlpha(QColor color, qreal factor) {
    return withAlpha(color, qRound(color.alpha() * factor));
}

QString cssRgba(const QColor &c) {
    return QStringLiteral("rgba(%1,%2,%3,%4)").arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());
}

qreal smoothStep(qreal edge0, qreal edge1, qreal x) {
    const qreal t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Smooth Gaussian-like radial falloff eliminates visible circular rings.
void paintAmbientOrb(QPainter &painter, QPointF center, qreal radius, QColor color) {
    if (color.alpha() <= 0) return;
    QRadialGradient orb(center, radius);
    orb.setColorAt(0.00, color);
    orb.setColorAt(0.22, scaleAlpha(color, 0.80));
    orb.setColorAt(0.45, scaleAlpha(color, 0.44));
    orb.setColorAt(0.68, scaleAlpha(color, 0.15));
    orb.setColorAt(0.86, scaleAlpha(color, 0.03));
    orb.setColorAt(1.00, withAlpha(color, 0));
    painter.fillRect(QRectF(0, 0, 1, 1), orb);
}

// Subtle 4x4 ordered dithering breaks 8-bit gradient banding on wide ambient glows.
void ditherPremultiplied(QImage &image) {
    static constexpr int bayer[4][4] = {
        { 0,  8,  2, 10},
        {12,  4, 14,  6},
        { 3, 11,  1,  9},
        {15,  7, 13,  5}
    };
    const int width = image.width();
    const int height = image.height();
    for (int y = 0; y < height; ++y) {
        auto *row = reinterpret_cast<QRgb *>(image.scanLine(y));
        const int *pattern = bayer[y & 3];
        for (int x = 0; x < width; ++x) {
            const QRgb pixel = row[x];
            const int a = qAlpha(pixel);
            if (a <= 2) continue;
            const int delta = pattern[x & 3] >= 8 ? 1 : -1;
            const int r = std::clamp(qRed(pixel) + delta, 0, a);
            const int g = std::clamp(qGreen(pixel) + delta, 0, a);
            const int b = std::clamp(qBlue(pixel) + delta, 0, a);
            row[x] = qRgba(r, g, b, a);
        }
    }
}

// SDF-based Liquid Glass edge refraction + subtle chromatic aberration (inspired by rdev/liquid-glass-react).
// Keeps the capsule center crystal-clear for typography while physically bending light along the curved rim.
void drawSdfLiquidRefraction(QPainter &painter, const QWidget *control, const GlassPane *pane,
                             const QRectF &box, qreal radius, qreal bendStrength, qreal opacity) {
    if (!pane || pane->backdrop().isNull() || pane->width() <= 0 || pane->height() <= 0 || opacity <= 0)
        return;
    const QImage &backdrop = pane->backdrop();
    const int bw = backdrop.width();
    const int bh = backdrop.height();
    if (bw < 4 || bh < 4 || box.width() < 8 || box.height() < 8) return;

    // Sample on a half-resolution grid (typically ~75x17 pixels) for 120fps fluid speed.
    const int sw = std::clamp(qRound(box.width() * 0.5), 16, 180);
    const int sh = std::clamp(qRound(box.height() * 0.5), 10, 48);
    QImage lensImg(sw, sh, QImage::Format_ARGB32_Premultiplied);

    const QPoint origin = control->mapTo(pane, QPoint());
    const qreal sx = qreal(bw) / pane->width();
    const qreal sy = qreal(bh) / pane->height();
    const qreal srcLeft = (origin.x() + box.left()) * sx;
    const qreal srcTop = (origin.y() + box.top()) * sy;
    const qreal srcW = box.width() * sx;
    const qreal srcH = box.height() * sy;

    const qreal halfW = sw * 0.5;
    const qreal halfH = sh * 0.5;
    const qreal r = halfH;
    const qreal straightHalfW = qMax(0.0, halfW - r);
    const qreal maxShift = qMin(srcW, srcH) * 0.22 * bendStrength;
    const qreal aberration = maxShift * 0.24;

    const auto samplePixel = [&](qreal fx, qreal fy) -> QRgb {
        const int ix = std::clamp(qRound(fx), 0, bw - 1);
        const int iy = std::clamp(qRound(fy), 0, bh - 1);
        return reinterpret_cast<const QRgb *>(backdrop.constScanLine(iy))[ix];
    };

    for (int y = 0; y < sh; ++y) {
        auto *dst = reinterpret_cast<QRgb *>(lensImg.scanLine(y));
        const qreal py = (y + 0.5) - halfH;
        const qreal v = (y + 0.5) / sh;
        for (int x = 0; x < sw; ++x) {
            const qreal px = (x + 0.5) - halfW;
            const qreal u = (x + 0.5) / sw;

            // Signed distance inside capsule (0 at border, -r along spine)
            const qreal qx = std::abs(px) - straightHalfW;
            const qreal dx = qMax(qx, 0.0);
            const qreal dist = std::hypot(dx, py);
            const qreal sdf = dist - r;
            const qreal edgeDepth = std::clamp(-sdf / r, 0.0, 1.0);
            const qreal rimFactor = 1.0 - smoothStep(0.0, 0.62, edgeDepth);
            const qreal bend = rimFactor * rimFactor * maxShift;

            // Outward normal on capsule bevel -> bend rays inward like a convex crown-glass droplet
            qreal nx = 0.0, ny = 0.0;
            if (dist > 0.001) {
                nx = (px >= 0.0 ? dx : -dx) / dist;
                ny = py / dist;
            }
            const qreal baseX = srcLeft + u * srcW;
            const qreal baseY = srcTop + v * srcH;

            if (bend < 0.35) {
                dst[x] = samplePixel(baseX - nx * bend, baseY - ny * bend);
            } else {
                const qreal ca = rimFactor * aberration;
                const QRgb pR = samplePixel(baseX - nx * (bend + ca), baseY - ny * (bend + ca));
                const QRgb pG = samplePixel(baseX - nx * bend,        baseY - ny * bend);
                const QRgb pB = samplePixel(baseX - nx * (bend - ca), baseY - ny * (bend - ca));
                const int a = qAlpha(pG);
                dst[x] = qRgba(std::clamp(qRed(pR), 0, a),
                               std::clamp(qGreen(pG), 0, a),
                               std::clamp(qBlue(pB), 0, a), a);
            }
        }
    }

    QPainterPath clip;
    clip.addRoundedRect(box, radius, radius);
    painter.save();
    painter.setClipPath(clip, Qt::IntersectClip);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.setOpacity(painter.opacity() * opacity);
    painter.drawImage(box, lensImg);
    painter.restore();
}

// Soft two-tier floating shadow clipped strictly outside the capsule so translucent glass stays crystal clear.
void drawGlassShadow(QPainter &p, const QRectF &box, qreal radius, const QColor &tint, qreal elevation) {
    if (tint.alpha() <= 0) return;
    p.save();
    QPainterPath outside;
    outside.addRect(box.adjusted(-6.0, -6.0, 6.0, 6.0));
    QPainterPath cutout;
    cutout.addRoundedRect(box, radius, radius);
    p.setClipPath(outside.subtracted(cutout), Qt::IntersectClip);
    p.setPen(Qt::NoPen);
    const qreal lift = 0.9 + 1.1 * elevation;
    p.setBrush(scaleAlpha(tint, 0.45 + 0.35 * elevation));
    p.drawRoundedRect(box.adjusted(-0.8, lift, 0.8, lift + 1.2), radius + 0.8, radius + 0.8);
    p.setBrush(scaleAlpha(tint, 0.72 + 0.25 * elevation));
    p.drawRoundedRect(box.translated(0, 0.7 + 0.6 * elevation), radius, radius);
    p.restore();
}

// Physical Liquid Glass optics: curved dome sheen, prismatic micro-dispersion lip, internal caustic & cursor rim.
void drawLiquidGlassOptics(QPainter &p, const QRectF &box, qreal radius, const QPointF &focal,
                           qreal hover, bool dark, bool primary, bool nativeGlass, bool frosted) {
    const qreal h = std::clamp(hover, 0.0, 1.0);
    p.save();

    // 1. Overhead curved dome sheen + bottom refractive caustic bounce
    QLinearGradient dome(box.topLeft(), box.bottomLeft());
    if (primary) {
        dome.setColorAt(0.00, QColor(255, 255, 255, nativeGlass ? 46 : 64));
        dome.setColorAt(0.40, QColor(255, 255, 255, 8));
        dome.setColorAt(0.78, Qt::transparent);
        dome.setColorAt(1.00, QColor(255, 255, 255, nativeGlass ? 22 : 34));
    } else if (nativeGlass) {
        dome.setColorAt(0.00, QColor(255, 255, 255, dark ? 22 : 42));
        dome.setColorAt(0.42, Qt::transparent);
        dome.setColorAt(1.00, QColor(255, 255, 255, dark ? 12 : 28));
    } else {
        dome.setColorAt(0.00, QColor(255, 255, 255, dark ? 30 : (frosted ? 48 : 88)));
        dome.setColorAt(0.42, Qt::transparent);
        dome.setColorAt(0.80, Qt::transparent);
        dome.setColorAt(1.00, QColor(255, 255, 255, dark ? 18 : (frosted ? 24 : 52)));
    }
    p.setPen(Qt::NoPen);
    p.setBrush(dome);
    p.drawRoundedRect(box, radius, radius);

    // 2. Hover wakes the droplet with luminous internal caustic + silky glow
    if (h > 0.001) {
        const int liftAlpha = primary
            ? (nativeGlass ? 28 : 34)
            : (dark ? (nativeGlass ? 24 : 30) : (nativeGlass ? 38 : (frosted ? 38 : 50)));
        p.setBrush(QColor(255, 255, 255, qRound(liftAlpha * h)));
        p.drawRoundedRect(box, radius, radius);

        QRadialGradient caustic(focal, qMax(box.width() * 0.56, box.height() * 1.85));
        const int peak = primary
            ? (nativeGlass ? 70 : 86)
            : (dark ? (nativeGlass ? 58 : 72) : (nativeGlass ? 98 : (frosted ? 84 : 124)));
        caustic.setColorAt(0.00, QColor(255, 255, 255, qRound(peak * h)));
        caustic.setColorAt(0.48, QColor(255, 255, 255, qRound(peak * 0.30 * h)));
        caustic.setColorAt(1.00, Qt::transparent);
        p.setBrush(caustic);
        p.drawRoundedRect(box, radius, radius);
    }

    // 3. Curved bevel rim + inner thickness facet + delicate prismatic edge dispersion
    if (!nativeGlass) {
        QLinearGradient rim(box.topLeft(), box.bottomLeft());
        if (primary) {
            rim.setColorAt(0.00, QColor(255, 255, 255, 165 + qRound(55 * h)));
            rim.setColorAt(0.45, QColor(255, 255, 255, 42 + qRound(34 * h)));
            rim.setColorAt(1.00, QColor(255, 255, 255, 86 + qRound(48 * h)));
        } else if (dark) {
            rim.setColorAt(0.00, QColor(255, 255, 255, (frosted ? 76 : 108) + qRound(76 * h)));
            rim.setColorAt(0.48, QColor(255, 255, 255, 26 + qRound(32 * h)));
            rim.setColorAt(1.00, QColor(255, 255, 255, (frosted ? 42 : 66) + qRound(48 * h)));
        } else {
            rim.setColorAt(0.00, QColor(255, 255, 255, 224 + qRound(31 * h)));
            rim.setColorAt(0.48, QColor(255, 255, 255, (frosted ? 88 : 118) + qRound(42 * h)));
            rim.setColorAt(0.82, QColor(124, 140, 168, frosted ? 38 : 28));
            rim.setColorAt(1.00, QColor(255, 255, 255, (frosted ? 132 : 168) + qRound(46 * h)));
        }
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QBrush(rim), 1.0));
        p.drawRoundedRect(box, radius, radius);

        const QRectF inner = box.adjusted(1.0, 1.0, -1.0, -1.0);
        if (inner.height() > 6) {
            const qreal innerR = inner.height() * 0.5;
            // Subtle ice-cyan to soft-lavender inner prismatic refraction sheen on crystal glass
            QLinearGradient innerBevel(inner.topLeft(), inner.bottomRight());
            if (!frosted && !primary) {
                innerBevel.setColorAt(0.00, dark ? QColor(186, 232, 255, 42 + qRound(26 * h))
                                                 : QColor(255, 255, 255, 108 + qRound(44 * h)));
                innerBevel.setColorAt(0.48, Qt::transparent);
                innerBevel.setColorAt(1.00, dark ? QColor(214, 198, 255, 34 + qRound(22 * h))
                                                 : QColor(210, 224, 252, 62 + qRound(28 * h)));
            } else {
                innerBevel.setColorAt(0.00, QColor(255, 255, 255, dark ? 28 : 56));
                innerBevel.setColorAt(0.45, Qt::transparent);
                innerBevel.setColorAt(1.00, dark ? QColor(0, 0, 0, 24)
                                                 : QColor(92, 108, 138, primary ? 24 : 16));
            }
            p.setPen(QPen(QBrush(innerBevel), 0.85));
            p.drawRoundedRect(inner, innerR, innerR);
        }
    }

    // 4. Cursor-tracking specular border highlight (Liquid Glass / visionOS optical signature)
    if (h > 0.001) {
        if (nativeGlass && !primary && !dark) {
            QLinearGradient glassLip(box.topLeft(), box.bottomLeft());
            glassLip.setColorAt(0.0, QColor(255, 255, 255, qRound(165 * h)));
            glassLip.setColorAt(0.6, Qt::transparent);
            glassLip.setColorAt(1.0, QColor(64, 82, 118, qRound(30 * h)));
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QBrush(glassLip), 1.0));
            p.drawRoundedRect(box, radius, radius);
        }
        QRadialGradient rimSpecular(focal, qMax(box.width() * 0.52, box.height() * 1.55));
        const int rimPeak = primary ? 230 : (dark ? 192 : 246);
        rimSpecular.setColorAt(0.00, QColor(255, 255, 255, qRound(rimPeak * h)));
        rimSpecular.setColorAt(0.55, QColor(255, 255, 255, qRound(rimPeak * 0.34 * h)));
        rimSpecular.setColorAt(1.00, QColor(255, 255, 255, qRound((dark ? 24 : 36) * h)));
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QBrush(rimSpecular), 1.25));
        p.drawRoundedRect(box, radius, radius);
    }

    p.restore();
}

// Re-tint monochrome template icons (e.g. SF Symbols) so primary buttons render crisp white icons + white text.
QIcon tintedIcon(const QIcon &source, const QSize &size, qreal dpr, const QColor &color) {
    if (source.isNull() || size.isEmpty()) return source;
    QPixmap pixmap = source.pixmap(size, dpr);
    if (pixmap.isNull()) return source;
    QPainter painter(&pixmap);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(QRectF(QPointF(0, 0), pixmap.deviceIndependentSize()), color);
    painter.end();
    return QIcon(pixmap);
}

void updateWidgetSubtree(QWidget *root) {
    if (!root) return;
    root->update();
    for (auto *child : root->findChildren<QWidget *>()) child->update();
}
} // namespace

bool darkMode() {
    const auto scheme = QApplication::styleHints()->colorScheme();
    return scheme == Qt::ColorScheme::Dark ||
           (scheme == Qt::ColorScheme::Unknown && QApplication::palette().window().color().lightness() < 128);
}

bool highContrast() {
    return QApplication::styleHints()->accessibility()->contrastPreference() == Qt::ContrastPreference::HighContrast;
}

ThemePalette currentThemePalette() {
    return gThemePalette;
}

void setThemePalette(ThemePalette palette) {
    if (gThemePalette == palette) return;
    gThemePalette = palette;
    for (qsizetype i = gActivePanes.size() - 1; i >= 0; --i) {
        if (!gActivePanes.at(i)) gActivePanes.removeAt(i);
    }
    const auto panes = gActivePanes;
    for (const auto &pane : panes) {
        if (pane) pane->updateTheme();
    }
}

ThemeColors themeColors(ThemePalette palette, GlassStyle style, bool dark) {
    const bool frosted = style == GlassStyle::Frosted;
    ThemeColors c;

    // Leave native glass tint transparent on regular controls so macOS 26 samples context organically.
    c.nativeGlassTint = QColor(0, 0, 0, 0);

    if (palette == ThemePalette::Ocean) {
        if (!dark) {
            c.ink = QColor("#182233");
            c.muted = QColor("#536076");
            c.accent = QColor("#2E5DA8");
            c.accentStart = QColor("#5283D8");
            c.accentEnd = QColor("#5283D8");
            c.accentSoft = QColor("#396BC0");
            c.secondaryAccent = QColor("#6C63BE");
            c.danger = QColor("#C14358");
            c.focus = QColor("#5B89DA");
            c.disabled = QColor("#8894A7");
            c.windowBase = QColor("#EFF3FA");
            c.windowBaseBottom = QColor("#E7EDF8");
            c.veilStart = QColor(248, 251, 255, frosted ? 84 : 46);
            c.veilEnd = QColor(238, 243, 252, frosted ? 68 : 34);
            c.glowA = QColor(136, 184, 246, frosted ? 70 : 84);
            c.glowB = QColor(188, 178, 244, frosted ? 64 : 76);
            c.glowC = QColor(156, 200, 248, frosted ? 60 : 72);
            c.glowD = QColor(220, 232, 252, frosted ? 74 : 82);
            c.primaryTop = QColor("#5888DC");
            c.primaryMid = QColor("#5283D8");
            c.primaryBottom = QColor("#4A7AD0");
            c.primaryGlow = QColor(78, 126, 212, frosted ? 56 : 48);
            c.nativePrimaryTint = QColor(76, 128, 216, frosted ? 168 : 138);
        } else {
            c.ink = QColor("#F2F6FF");
            c.muted = QColor("#B4C1D9");
            c.accent = QColor("#9AC2F8");
            c.accentStart = QColor("#5E8FE2");
            c.accentEnd = QColor("#5E8FE2");
            c.accentSoft = QColor("#8AB6F4");
            c.secondaryAccent = QColor("#C4BAFA");
            c.danger = QColor("#F59CA8");
            c.focus = QColor("#88B4F2");
            c.disabled = QColor("#808EA8");
            c.windowBase = QColor("#111623");
            c.windowBaseBottom = QColor("#0D111C");
            c.veilStart = QColor(16, 22, 37, frosted ? 96 : 60);
            c.veilEnd = QColor(12, 16, 29, frosted ? 84 : 48);
            c.glowA = QColor(48, 108, 206, frosted ? 80 : 94);
            c.glowB = QColor(104, 86, 194, frosted ? 70 : 84);
            c.glowC = QColor(40, 94, 184, frosted ? 68 : 80);
            c.glowD = QColor(116, 138, 196, frosted ? 50 : 60);
            c.primaryTop = QColor("#6292E6");
            c.primaryMid = QColor("#5A8BE0");
            c.primaryBottom = QColor("#5080D4");
            c.primaryGlow = QColor(90, 140, 228, frosted ? 68 : 58);
            c.nativePrimaryTint = QColor(88, 138, 226, frosted ? 174 : 144);
        }
    } else if (palette == ThemePalette::Neutral) {
        if (!dark) {
            c.ink = QColor("#1D222B");
            c.muted = QColor("#5B6473");
            c.accent = QColor("#2B3240");
            c.accentStart = QColor("#555F70");
            c.accentEnd = QColor("#555F70");
            c.accentSoft = QColor("#3E4756");
            c.secondaryAccent = QColor("#6C7688");
            c.danger = QColor("#BA4356");
            c.focus = QColor("#687488");
            c.disabled = QColor("#8E96A3");
            c.windowBase = QColor("#F1F2F5");
            c.windowBaseBottom = QColor("#E8EBF0");
            c.veilStart = QColor(252, 253, 255, frosted ? 92 : 54);
            c.veilEnd = QColor(240, 242, 246, frosted ? 74 : 40);
            c.glowA = QColor(255, 255, 255, frosted ? 110 : 122);
            c.glowB = QColor(196, 204, 218, frosted ? 66 : 76);
            c.glowC = QColor(216, 222, 232, frosted ? 70 : 80);
            c.glowD = QColor(255, 255, 255, frosted ? 92 : 100);
            c.primaryTop = QColor("#4E5869");
            c.primaryMid = QColor("#475060");
            c.primaryBottom = QColor("#3F4858");
            c.primaryGlow = QColor(64, 74, 90, frosted ? 48 : 40);
            c.nativePrimaryTint = QColor(70, 80, 96, frosted ? 172 : 142);
        } else {
            c.ink = QColor("#F3F5F8");
            c.muted = QColor("#B4BAC6");
            c.accent = QColor("#E6EAF3");
            c.accentStart = QColor("#8D97A9");
            c.accentEnd = QColor("#8D97A9");
            c.accentSoft = QColor("#CDD4E2");
            c.secondaryAccent = QColor("#AEB6C6");
            c.danger = QColor("#F59EA9");
            c.focus = QColor("#C0C8D6");
            c.disabled = QColor("#7E8694");
            c.windowBase = QColor("#14161B");
            c.windowBaseBottom = QColor("#0F1116");
            c.veilStart = QColor(21, 24, 30, frosted ? 98 : 64);
            c.veilEnd = QColor(15, 17, 22, frosted ? 86 : 52);
            c.glowA = QColor(136, 146, 166, frosted ? 54 : 66);
            c.glowB = QColor(90, 98, 114, frosted ? 50 : 60);
            c.glowC = QColor(108, 118, 136, frosted ? 46 : 56);
            c.glowD = QColor(172, 182, 198, frosted ? 36 : 46);
            c.primaryTop = QColor("#6E788B");
            c.primaryMid = QColor("#667082");
            c.primaryBottom = QColor("#5C6577");
            c.primaryGlow = QColor(148, 160, 182, frosted ? 48 : 42);
            c.nativePrimaryTint = QColor(102, 112, 132, frosted ? 172 : 142);
        }
    } else {
        // ThemePalette::Aurora — soft mist teal + ice blue + gentle lavender
        if (!dark) {
            c.ink = QColor("#182435");
            c.muted = QColor("#516176");
            c.accent = QColor("#217471");
            c.accentStart = QColor("#3F9D99");
            c.accentEnd = QColor("#3F9D99");
            c.accentSoft = QColor("#28817D");
            c.secondaryAccent = QColor("#6C61B8");
            c.danger = QColor("#BD4056");
            c.focus = QColor("#49A39F");
            c.disabled = QColor("#8593A6");
            c.windowBase = QColor("#EEF4F8");
            c.windowBaseBottom = QColor("#E7EFF6");
            c.veilStart = QColor(246, 252, 255, frosted ? 84 : 46);
            c.veilEnd = QColor(236, 246, 250, frosted ? 68 : 34);
            c.glowA = QColor(124, 202, 218, frosted ? 70 : 84);
            c.glowB = QColor(182, 176, 238, frosted ? 62 : 74);
            c.glowC = QColor(122, 214, 200, frosted ? 64 : 78);
            c.glowD = QColor(154, 194, 238, frosted ? 58 : 70);
            c.primaryTop = QColor("#45A29E");
            c.primaryMid = QColor("#3E9B97");
            c.primaryBottom = QColor("#37918D");
            c.primaryGlow = QColor(62, 156, 152, frosted ? 54 : 46);
            c.nativePrimaryTint = QColor(60, 154, 150, frosted ? 166 : 136);
        } else {
            c.ink = QColor("#F2F6FF");
            c.muted = QColor("#B2C2D8");
            c.accent = QColor("#8EE4DD");
            c.accentStart = QColor("#4BB3AE");
            c.accentEnd = QColor("#4BB3AE");
            c.accentSoft = QColor("#80DCD5");
            c.secondaryAccent = QColor("#C5B6FA");
            c.danger = QColor("#F59CA8");
            c.focus = QColor("#7AD4CE");
            c.disabled = QColor("#8191A9");
            c.windowBase = QColor("#101824");
            c.windowBaseBottom = QColor("#0C131E");
            c.veilStart = QColor(16, 26, 40, frosted ? 96 : 60);
            c.veilEnd = QColor(11, 19, 31, frosted ? 84 : 48);
            c.glowA = QColor(38, 138, 156, frosted ? 78 : 92);
            c.glowB = QColor(92, 84, 166, frosted ? 68 : 80);
            c.glowC = QColor(30, 144, 138, frosted ? 70 : 84);
            c.glowD = QColor(54, 102, 174, frosted ? 60 : 72);
            c.primaryTop = QColor("#51B8B3");
            c.primaryMid = QColor("#49B0AB");
            c.primaryBottom = QColor("#40A29D");
            c.primaryGlow = QColor(72, 176, 170, frosted ? 66 : 56);
            c.nativePrimaryTint = QColor(70, 174, 168, frosted ? 172 : 142);
        }
    }

    if (!dark) {
        c.cardTop = frosted ? QColor(255, 255, 255, 174) : QColor(255, 255, 255, 112);
        c.cardBottom = frosted ? QColor(246, 249, 254, 138) : QColor(252, 254, 255, 68);
        c.cardBorder = frosted ? QColor(92, 108, 136, 36) : QColor(255, 255, 255, 116);
        c.cardTopHighlight = frosted ? QColor(255, 255, 255, 186) : QColor(255, 255, 255, 208);
        c.line = QColor(45, 61, 88, frosted ? 26 : 20);
        c.track = frosted ? QColor(36, 50, 78, 22) : QColor(36, 50, 78, 16);
        c.inputSurface = frosted ? QColor(255, 255, 255, 180) : QColor(255, 255, 255, 124);
        c.inputBorder = QColor(74, 92, 124, frosted ? 52 : 42);
    } else {
        c.cardTop = frosted ? QColor(40, 47, 62, 160) : QColor(255, 255, 255, 24);
        c.cardBottom = frosted ? QColor(26, 31, 44, 140) : QColor(255, 255, 255, 11);
        c.cardBorder = frosted ? QColor(210, 224, 250, 34) : QColor(225, 238, 255, 34);
        c.cardTopHighlight = frosted ? QColor(240, 246, 255, 58) : QColor(242, 248, 255, 74);
        c.line = QColor(215, 228, 252, frosted ? 30 : 24);
        c.track = frosted ? QColor(8, 12, 22, 88) : QColor(10, 15, 28, 58);
        c.inputSurface = frosted ? QColor(28, 34, 48, 166) : QColor(255, 255, 255, 20);
        c.inputBorder = QColor(198, 216, 248, frosted ? 56 : 46);
    }
    return c;
}

#ifdef Q_OS_WIN
bool settingsMotionAllowed() {
    BOOL animate = FALSE;
    return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0) && animate;
}
#endif

GlassPane::GlassPane(QWidget *parent, GlassStyle style) : QWidget(parent), style_(style) {
#ifdef Q_OS_MACOS
    // Qt must request an alpha channel before creating its native window.
    parent->setAttribute(Qt::WA_TranslucentBackground);
#endif
    gActivePanes.append(QPointer<GlassPane>(this));
    auto *frame = new QVBoxLayout(parent);
    frame->setContentsMargins(0, 0, 0, 0);
    frame->addWidget(this);
    auto *hints = QApplication::styleHints();
    connect(hints, &QStyleHints::colorSchemeChanged, this, [this] { updateTheme(); });
    connect(hints->accessibility(), &QAccessibilityHints::contrastPreferenceChanged,
            this, [this] { updateTheme(); });
    updateTheme();
}

GlassPane::~GlassPane() {
    gActivePanes.removeAll(QPointer<GlassPane>(this));
}

void GlassPane::addGlass(QWidget *control) {
#ifdef Q_OS_MACOS
    if (materialInstalled_) return;
#endif
    control->setProperty("glass", true);
    controls_.append(QPointer<QWidget>(control));
}

bool GlassPane::hasNativeGlass(const QWidget *control) const {
    if (!nativeGlass_ || !translucent_ || highContrast_ || !control) return false;
    if (!window() || !window()->isActiveWindow()) return false;
    for (const auto &entry : controls_) {
        if (entry.data() == control) return true;
    }
    return false;
}

void GlassPane::notifyGlassMotion() {
#ifdef Q_OS_MACOS
    if (syncGlass_ && nativeGlass_ && translucent_ && !highContrast_) syncGlass_();
#endif
}

void GlassPane::updateTheme() {
    dark_ = darkMode();
    highContrast_ = highContrast();
    refreshBackdrop();
    if (highContrast_) {
        setStyleSheet({});
        updateWidgetSubtree(this);
        return;
    }

    const auto c = themeColors(gThemePalette, style_, dark_);
    const bool frosted = style_ == GlassStyle::Frosted;
    const QColor handleTop = QColor("#ffffff");
    const QColor handleBottom = dark_ ? QColor("#eef2f8") : QColor("#f5f8fc");
    const QColor handleBorder = dark_ ? QColor(255, 255, 255, 138) : QColor(15, 23, 42, 32);
    const QColor handleHoverBorder = dark_ ? QColor(255, 255, 255, 210) : QColor(15, 23, 42, 56);
    const QColor scrollThumb = dark_ ? QColor(218, 230, 255, 58) : QColor(56, 74, 108, 50);
    const QColor scrollThumbHover = dark_ ? QColor(228, 238, 255, 96) : QColor(56, 74, 108, 84);
    const QColor selectionBg = withAlpha(c.accentStart, dark_ ? 98 : 66);

    // Native file pickers and confirmation dialogs are outside this style scope.
    QString sheet = QStringLiteral(R"(
        QLabel, QCheckBox, QPlainTextEdit, QPushButton { color: @ink; }
        QLabel#title { font-size: 21px; font-weight: 600; }
        QLabel#heading, QLabel#percentage { font-weight: 600; }
        QLabel#secondary { color: @muted; }
        QFrame#card {
            background: qlineargradient(x1:0,y1:0,x2:0.25,y2:1,stop:0 @cardTop,stop:1 @cardBottom);
            border: 1px solid @cardBorder; border-top-color: @cardTopHighlight; border-radius: @cardRadius;
        }
        QFrame#scope { background: transparent; border: none; border-radius: 19px; }
        QFrame#rule { background: @line; border: none; }
        QScrollArea, QListView { background: transparent; border: none; }
        QScrollBar:vertical {
            background: transparent; width: 6px; margin: 4px 1px;
        }
        QScrollBar::handle:vertical {
            background: @scrollThumb; border-radius: 3px; min-height: 28px;
        }
        QScrollBar::handle:vertical:hover { background: @scrollThumbHover; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical,
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
            background: transparent; height: 0px;
        }
        QLineEdit {
            background: @inputSurface; border: 1px solid @inputBorder; border-radius: 12px;
            padding: 6px 11px; min-height: 20px; color: @ink;
        }
        QLineEdit:focus { border-color: @focus; }
        QLineEdit:disabled { color: @disabled; border-color: @cardBorder; }
        QPlainTextEdit {
            background: transparent; border: none; padding: 0; color: @muted;
            selection-background-color: @selectionBg; selection-color: @ink;
        }
        QPlainTextEdit:focus { border: none; background: transparent; outline: none; }
        QPushButton {
            background: transparent; border: none; border-radius: 16px;
            padding: 6px 14px; min-height: 20px; font-weight: 500;
        }
        QPushButton#quiet, QPushButton#danger {
            background: transparent; color: @muted; padding: 5px 10px;
        }
        QPushButton#danger:enabled { color: @red; }
        QPushButton#primary { color: #ffffff; font-weight: 600; }
        QPushButton#primary:disabled { color: rgba(255,255,255,175); }
        QFrame#scope QPushButton {
            color: @muted; background: transparent; border: 1px solid transparent;
            border-radius: 15px; padding: 4px 10px;
        }
        QFrame#scope QPushButton:checked { color: @accent; font-weight: 600; }
        QFrame#scope QPushButton:disabled { color: @disabled; background: transparent; border-color: transparent; }
        QFrame#scope QPushButton:enabled:focus { border-color: @focus; }
        QSlider:horizontal { min-height: 24px; }
        QSlider::groove:horizontal { height: 6px; border-radius: 3px; background: @line; }
        QSlider::sub-page:horizontal {
            border-radius: 3px;
            background: @accentStart;
        }
        QSlider::handle:horizontal {
            width: 22px; height: 16px; margin: -5px 0; border-radius: 8px;
            border: 1px solid @handleBorder;
            background: qlineargradient(x1:0,y1:0,x2:0,y2:1,stop:0 @handleTop,stop:1 @handleBottom);
        }
        QSlider::handle:horizontal:hover {
            border-color: @handleHoverBorder;
            background: #ffffff;
        }
        QSlider::handle:horizontal:focus { border-color: @focus; }
        QProgressBar {
            border: none; border-radius: 4px; background: @line; min-height: 7px; max-height: 7px;
        }
        QProgressBar::chunk {
            border-radius: 4px;
            background: @accentStart;
        }
    )");

    const std::pair<const char *, QString> tokens[] = {
        {"@ink", c.ink.name()},
        {"@muted", c.muted.name()},
        {"@accentStart", c.accentStart.name()},
        {"@accentEnd", c.accentEnd.name()},
        {"@accent", c.accent.name()},
        {"@red", c.danger.name()},
        {"@focus", c.focus.name()},
        {"@disabled", c.disabled.name()},
        {"@cardTopHighlight", cssRgba(c.cardTopHighlight)},
        {"@cardTop", cssRgba(c.cardTop)},
        {"@cardBottom", cssRgba(c.cardBottom)},
        {"@cardBorder", cssRgba(c.cardBorder)},
        {"@cardRadius", frosted ? QStringLiteral("16px") : QStringLiteral("20px")},
        {"@scrollThumbHover", cssRgba(scrollThumbHover)},
        {"@scrollThumb", cssRgba(scrollThumb)},
        {"@selectionBg", cssRgba(selectionBg)},
        {"@line", cssRgba(c.line)},
        {"@inputSurface", cssRgba(c.inputSurface)},
        {"@inputBorder", cssRgba(c.inputBorder)},
        {"@handleTop", handleTop.name()},
        {"@handleBottom", handleBottom.name()},
        {"@handleHoverBorder", cssRgba(handleHoverBorder)},
        {"@handleBorder", cssRgba(handleBorder)}
    };
    for (const auto &[key, value] : tokens) sheet.replace(QLatin1StringView(key), value);
    setStyleSheet(sheet);
#ifdef Q_OS_MACOS
    if (syncGlass_) syncGlass_();
#endif
    updateWidgetSubtree(this);
}

void GlassPane::refreshBackdrop() {
    if (highContrast_) {
        backdrop_ = {};
    } else {
        const auto c = themeColors(gThemePalette, style_, dark_);
        const qreal glowBoost = translucent_ ? 0.88 : 1.24;
        const qreal veilBoost = translucent_ ? 0.82 : 1.00;
        backdrop_ = QImage(720, 600, QImage::Format_ARGB32_Premultiplied);
        backdrop_.fill(Qt::transparent);
        QPainter p(&backdrop_);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(720, 600);

        QLinearGradient veil(0, 0, 0.72, 1);
        veil.setColorAt(0.0, scaleAlpha(c.veilStart, veilBoost));
        veil.setColorAt(1.0, scaleAlpha(c.veilEnd, veilBoost));
        p.fillRect(QRectF(0, 0, 1, 1), veil);

        paintAmbientOrb(p, QPointF(-0.04, 0.06), 0.88, scaleAlpha(c.glowA, glowBoost));
        paintAmbientOrb(p, QPointF(0.96, 0.14), 0.82, scaleAlpha(c.glowB, glowBoost));
        paintAmbientOrb(p, QPointF(0.14, 0.98), 0.86, scaleAlpha(c.glowC, glowBoost));
        paintAmbientOrb(p, QPointF(0.90, 0.88), 0.78, scaleAlpha(c.glowD, glowBoost));

        QLinearGradient skylight(0, 0, 0, 0.42);
        skylight.setColorAt(0.0, QColor(255, 255, 255, dark_ ? (translucent_ ? 14 : 18)
                                                           : (translucent_ ? 46 : 64)));
        skylight.setColorAt(1.0, Qt::transparent);
        p.fillRect(QRectF(0, 0, 1, 0.42), skylight);
        p.end();
        ditherPremultiplied(backdrop_);
    }
#ifdef Q_OS_MACOS
    if (syncBackdrop_) syncBackdrop_(backdrop_);
#endif
}

void GlassPane::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    if (highContrast_) {
        painter.fillRect(rect(), palette().window());
        return;
    }
#ifdef Q_OS_MACOS
    if (translucent_ && syncBackdrop_) {
        painter.fillRect(rect(), Qt::transparent);
        return;
    }
#endif
    const auto c = themeColors(gThemePalette, style_, dark_);
    QLinearGradient base(rect().topLeft(), rect().bottomRight());
    base.setColorAt(0, c.windowBase);
    base.setColorAt(1, c.windowBaseBottom);
    painter.fillRect(rect(), base);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(rect(), backdrop_);
}

const GlassPane *findGlassPane(const QWidget *widget) {
    for (const auto *w = widget; w; w = w->parentWidget()) {
        if (const auto *pane = dynamic_cast<const GlassPane *>(w)) return pane;
    }
    return nullptr;
}

GlassPane *findGlassPane(QWidget *widget) {
    for (auto *w = widget; w; w = w->parentWidget()) {
        if (auto *pane = dynamic_cast<GlassPane *>(w)) return pane;
    }
    return nullptr;
}

GlassCard::GlassCard(QWidget *parent) : QFrame(parent) {
    setObjectName("card");
    setAttribute(Qt::WA_Hover);
    setMouseTracking(true);
}

GlassCard::~GlassCard() {
    if (auto *clock = SpringClock::instance(false)) clock->remove(this);
}

void GlassCard::wakePhysics() {
    if (!settingsMotionAllowed() || highContrast()) {
        spotlight_.snap(spotlight_.target);
        update();
        return;
    }
    if (physicsActive_) return;
    if (auto *clock = SpringClock::instance()) {
        physicsActive_ = true;
        clock->add(this, [this](qreal dt) {
            stepPhysics(dt);
            return physicsActive_;
        });
    }
}

void GlassCard::stepPhysics(qreal dt) {
    const bool active = spotlight_.step(dt, 0.002);
    physicsActive_ = active;
    update();
}

bool GlassCard::event(QEvent *event) {
    const auto type = event->type();
    if (!highContrast()) {
        if (type == QEvent::HoverEnter) {
            cursor_ = static_cast<QHoverEvent *>(event)->position();
            spotlight_.target = 1.0;
            wakePhysics();
        } else if (type == QEvent::HoverMove) {
            const auto pos = static_cast<QHoverEvent *>(event)->position();
            if ((pos - cursor_).manhattanLength() >= 2.0) {
                cursor_ = pos;
                if (spotlight_.value > 0.005 || spotlight_.target > 0.0) update();
            }
        } else if (type == QEvent::HoverLeave) {
            spotlight_.target = 0.0;
            wakePhysics();
        }
    }
    return QFrame::event(event);
}

void GlassCard::paintEvent(QPaintEvent *event) {
    QFrame::paintEvent(event);
    const qreal intensity = std::clamp(spotlight_.value, 0.0, 1.0);
    if (highContrast() || intensity <= 0.004) return;

    const auto *pane = findGlassPane(this);
    const GlassStyle glassStyle = pane ? pane->glassStyle() : GlassStyle::Crystal;
    const bool frosted = glassStyle == GlassStyle::Frosted;
    const bool dark = darkMode();
    const qreal radius = frosted ? 16.0 : 20.0;
    const QRectF bounds = QRectF(rect()).adjusted(0.6, 0.6, -0.6, -0.6);

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    // Subtle interior ambient glow (Magic UI MagicCard spotlight feel, kept whisper-soft)
    QRadialGradient bodyGlow(cursor_, 210.0);
    bodyGlow.setColorAt(0.0, QColor(255, 255, 255, qRound((dark ? 16 : 34) * intensity)));
    bodyGlow.setColorAt(0.55, QColor(255, 255, 255, qRound((dark ? 6 : 12) * intensity)));
    bodyGlow.setColorAt(1.0, Qt::transparent);
    p.setPen(Qt::NoPen);
    p.setBrush(bodyGlow);
    p.drawRoundedRect(bounds, radius, radius);

    // Soft spotlight specular rim along card glass edge
    QRadialGradient edgeGlow(cursor_, 185.0);
    edgeGlow.setColorAt(0.0, QColor(255, 255, 255, qRound((dark ? 102 : 210) * intensity)));
    edgeGlow.setColorAt(0.55, QColor(255, 255, 255, qRound((dark ? 32 : 76) * intensity)));
    edgeGlow.setColorAt(1.0, Qt::transparent);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QBrush(edgeGlow), 1.15));
    p.drawRoundedRect(bounds, radius, radius);
}

NumberFlowLabel::NumberFlowLabel(QString suffix, QWidget *parent)
    : QWidget(parent), suffix_(std::move(suffix)) {
    setObjectName("percentage");
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    setValue(0, false);
}

NumberFlowLabel::~NumberFlowLabel() {
    if (auto *clock = SpringClock::instance(false)) clock->remove(this);
}

void NumberFlowLabel::wakePhysics() {
    if (physicsActive_) return;
    if (auto *clock = SpringClock::instance()) {
        physicsActive_ = true;
        clock->add(this, [this](qreal dt) {
            stepPhysics(dt);
            return physicsActive_;
        });
    }
}

void NumberFlowLabel::stepPhysics(qreal dt) {
    bool anyActive = false;
    for (auto &d : digits_) {
        if (d.roll.step(dt, 0.002)) anyActive = true;
    }
    physicsActive_ = anyActive;
    update();
}

void NumberFlowLabel::setValue(int value, bool animated) {
    if (initialized_ && value == value_) return;
    const int oldValue = value_;
    value_ = value;
    const bool useMotion = initialized_ && animated && isVisible() && !highContrast() && settingsMotionAllowed();
    initialized_ = true;

    const QString text = QString::number(qMax(0, value));
    const int dir = value >= oldValue ? 1 : -1;
    QList<Digit> next(text.size());

    // Align digits from the least-significant (right) side so units/tens roll smoothly and '%' never shifts.
    const int oldCount = digits_.size();
    const int newCount = text.size();
    bool needSpring = false;
    for (int i = 0; i < newCount; ++i) {
        const int digitVal = text.at(i).unicode() - '0';
        const int fromRight = newCount - 1 - i;
        const int oldIdx = oldCount - 1 - fromRight;
        auto &slot = next[i];
        slot.current = digitVal;
        slot.direction = dir;
        if (useMotion && oldIdx >= 0) {
            const auto &prev = digits_.at(oldIdx);
            if (prev.current != digitVal) {
                slot.previous = prev.current;
                slot.roll.value = 0.0;
                slot.roll.target = 1.0;
                slot.roll.velocity = 0.0;
                needSpring = true;
            } else {
                slot.previous = digitVal;
                slot.roll.snap(1.0);
            }
        } else if (useMotion) {
            slot.previous = 0;
            slot.roll.value = 0.0;
            slot.roll.target = 1.0;
            slot.roll.velocity = 0.0;
            needSpring = true;
        } else {
            slot.previous = digitVal;
            slot.roll.snap(1.0);
        }
    }
    digits_ = std::move(next);
    setAccessibleName(text + suffix_);
    if (needSpring) wakePhysics();
    update();
}

QSize NumberFlowLabel::sizeHint() const {
    QFont f = font();
    f.setWeight(QFont::DemiBold);
    const QFontMetrics fm(f);
    int maxDigit = 0;
    for (int d = 0; d <= 9; ++d)
        maxDigit = qMax(maxDigit, fm.horizontalAdvance(QChar('0' + d)));
    const int width = qMax(48, maxDigit * 3 + fm.horizontalAdvance(suffix_) + 4);
    return QSize(width, fm.height() + 4);
}

void NumberFlowLabel::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QFont f = font();
    f.setWeight(QFont::DemiBold);
    p.setFont(f);
    const QFontMetrics fm(f);

    const auto *pane = findGlassPane(this);
    const auto c = currentThemeColors(pane ? pane->glassStyle() : GlassStyle::Crystal);
    const QColor ink = highContrast() ? palette().windowText().color() : c.ink;

    int digitW = 0;
    for (int d = 0; d <= 9; ++d)
        digitW = qMax(digitW, fm.horizontalAdvance(QChar('0' + d)));
    const int suffixW = fm.horizontalAdvance(suffix_);
    const int totalW = int(digits_.size()) * digitW + suffixW;
    const int startX = width() - totalW;
    const qreal slotH = fm.height() + 2.0;
    const qreal topY = (height() - slotH) * 0.5;
    const qreal travel = slotH * 0.88;

    p.save();
    p.setClipRect(QRectF(0, topY - 1.0, width(), slotH + 2.0));
    for (int i = 0; i < digits_.size(); ++i) {
        const auto &d = digits_.at(i);
        const qreal t = std::clamp(d.roll.value, 0.0, 1.0);
        const QRectF cell(startX + i * digitW, topY, digitW, slotH);
        if (t < 0.998) {
            const qreal outOpacity = std::pow(1.0 - t, 1.35);
            const qreal outY = -d.direction * travel * t;
            p.setPen(withAlpha(ink, qRound(ink.alpha() * outOpacity)));
            p.drawText(cell.translated(0, outY), Qt::AlignCenter, QString::number(d.previous));

            const qreal inOpacity = std::pow(t, 0.85);
            const qreal inY = d.direction * travel * (1.0 - t);
            p.setPen(withAlpha(ink, qRound(ink.alpha() * inOpacity)));
            p.drawText(cell.translated(0, inY), Qt::AlignCenter, QString::number(d.current));
        } else {
            p.setPen(ink);
            p.drawText(cell, Qt::AlignCenter, QString::number(d.current));
        }
    }
    p.setPen(ink);
    p.drawText(QRectF(startX + digits_.size() * digitW, topY, suffixW, slotH),
               Qt::AlignCenter, suffix_);
    p.restore();
}

VideoLabel::VideoLabel() {
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    setMinimumWidth(122);
}

void VideoLabel::setVideoText(const QString &value) {
    fullText_ = value;
    auto lines = value.split('\n');
    const auto metrics = fontMetrics();
    for (auto &line : lines) line = metrics.elidedText(line, Qt::ElideMiddle, width());
    setText(lines.join('\n'));
}

void VideoLabel::resizeEvent(QResizeEvent *event) {
    QLabel::resizeEvent(event);
    if (event->oldSize().width() != width()) setVideoText(fullText_);
}

GlassButton::GlassButton(const QString &text) : QPushButton(text) {
    setIconSize(QSize(15, 15));
    setAutoDefault(false);
    setAttribute(Qt::WA_Hover);
    setAttribute(Qt::WA_MacShowFocusRect, false);
    connect(this, &QPushButton::pressed, this, [this] {
        press_.target = 1.0;
        wakePhysics();
    });
    connect(this, &QPushButton::released, this, [this] {
        press_.target = 0.0;
        hover_.target = underMouse() ? 1.0 : 0.0;
        if (!underMouse()) {
            offsetX_.target = 0.0;
            offsetY_.target = 0.0;
        }
        wakePhysics();
    });
}

GlassButton::GlassButton(const QString &text, QIcon::ThemeIcon icon) : GlassButton(text) {
    setIcon(QIcon::fromTheme(icon));
}

GlassButton::~GlassButton() {
    if (auto *clock = SpringClock::instance(false)) clock->remove(this);
}

void GlassButton::wakePhysics() {
    if (!settingsMotionAllowed() || highContrast()) {
        hover_.snap(hover_.target);
        press_.snap(press_.target);
        offsetX_.snap(0.0);
        offsetY_.snap(0.0);
        update();
        if (auto *pane = findGlassPane(this)) {
            if (pane->hasNativeGlass(this)) pane->notifyGlassMotion();
        }
        return;
    }
    if (physicsActive_) return;
    if (auto *clock = SpringClock::instance()) {
        physicsActive_ = true;
        clock->add(this, [this](qreal dt) {
            stepPhysics(dt);
            return physicsActive_;
        });
    }
}

void GlassButton::stepPhysics(qreal dt) {
    bool active = false;
    active |= hover_.step(dt, 0.002);
    active |= press_.step(dt, 0.002);
    active |= offsetX_.step(dt, 0.02);
    active |= offsetY_.step(dt, 0.02);
    physicsActive_ = active;
    update();
    if (auto *pane = findGlassPane(this)) {
        if (pane->hasNativeGlass(this)) pane->notifyGlassMotion();
    }
}

void GlassButton::updateMagneticTarget(const QPointF &pos) {
    if (!settingsMotionAllowed() || width() <= 0 || height() <= 0) {
        offsetX_.target = 0.0;
        offsetY_.target = 0.0;
        return;
    }
    const qreal nx = std::clamp((pos.x() - width() * 0.5) / (width() * 0.5), -1.0, 1.0);
    const qreal ny = std::clamp((pos.y() - height() * 0.5) / (height() * 0.5), -1.0, 1.0);
    // Subtle magnetic elasticity inspired by rdev/liquid-glass-react (never blurs typography).
    offsetX_.target = nx * 1.6;
    offsetY_.target = ny * 1.1;
}

bool GlassButton::event(QEvent *event) {
    if (event->type() == QEvent::HoverMove && isEnabled() && !highContrast()) {
        const auto position = static_cast<QHoverEvent *>(event)->position();
        if ((position - highlight_).manhattanLength() >= 1.2) {
            highlight_ = position;
            updateMagneticTarget(position);
            wakePhysics();
            update();
        }
    } else if (event->type() == QEvent::HoverEnter && isEnabled()) {
        highlight_ = static_cast<QHoverEvent *>(event)->position();
        hover_.target = 1.0;
        updateMagneticTarget(highlight_);
        wakePhysics();
    } else if (event->type() == QEvent::HoverLeave) {
        hover_.target = 0.0;
        offsetX_.target = 0.0;
        offsetY_.target = 0.0;
        if (!isDown()) press_.target = 0.0;
        wakePhysics();
    }
    return QPushButton::event(event);
}

void GlassButton::paintEvent(QPaintEvent *event) {
    if (highContrast()) {
        QPushButton::paintEvent(event);
        return;
    }

    const auto *pane = findGlassPane(this);
    const GlassStyle glassStyle = pane ? pane->glassStyle() : GlassStyle::Crystal;
    const bool frosted = glassStyle == GlassStyle::Frosted;
    const bool nativeGlass = pane && pane->hasNativeGlass(this);
    const bool dark = darkMode();
    const auto c = currentThemeColors(glassStyle);

    const bool primary = objectName() == "primary";
    const bool danger = objectName() == "danger";
    const bool quiet = objectName() == "quiet" || danger;
    const qreal press = isEnabled() ? std::clamp(press_.value, 0.0, 1.0) : 0.0;
    const qreal glow = isEnabled() ? std::clamp(hover_.value, 0.0, 1.0) : 0.0;
    const QPointF mag = (isEnabled() && !quiet) ? QPointF(offsetX_.value, offsetY_.value) : QPointF();

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    // Magnetic cursor pull + crisp press depression (no hover scaling so fonts stay 100% sharp).
    if (!mag.isNull()) p.translate(mag);
    if (press > 0.001) {
        const qreal sx = 1.0 - (frosted ? 0.016 : 0.020) * press;
        const qreal sy = 1.0 - (frosted ? 0.022 : 0.028) * press;
        p.translate(rect().center());
        p.scale(sx, sy);
        p.translate(-rect().center());
    }
    if (!isEnabled()) p.setOpacity(0.54);

    const QRectF box = QRectF(rect()).adjusted(2.0, 1.5, -2.0, -1.5);
    const qreal r = box.height() * 0.5;
    const QPointF focal = glow > 0.001 ? (highlight_ - mag) : QPointF(box.center().x(), box.top());

    if (quiet) {
        const qreal strength = qMax(glow, press);
        if (strength > 0.001) {
            p.save();
            QColor tint = danger
                ? withAlpha(c.danger, dark ? qRound(44 * strength) : qRound(26 * strength))
                : (dark ? QColor(255, 255, 255, qRound(26 * strength))
                        : QColor(255, 255, 255, qRound(114 * strength)));
            QColor rim = danger
                ? withAlpha(c.danger, dark ? qRound(82 * strength) : qRound(66 * strength))
                : (dark ? QColor(255, 255, 255, qRound(56 * strength))
                        : QColor(255, 255, 255, qRound(202 * strength)));
            p.setBrush(tint);
            p.setPen(QPen(rim, 1.0));
            p.drawRoundedRect(box, r, r);
            if (glow > 0.001) {
                QRadialGradient caustic(focal, qMax(box.width() * 0.5, box.height() * 1.5));
                caustic.setColorAt(0.0, QColor(255, 255, 255, qRound((dark ? 44 : 88) * glow)));
                caustic.setColorAt(1.0, Qt::transparent);
                p.setPen(Qt::NoPen);
                p.setBrush(caustic);
                p.drawRoundedRect(box, r, r);
            }
            p.restore();
        }
    } else {
        p.save();
        if (!nativeGlass) {
            const QColor shadowColor = primary
                ? scaleAlpha(c.primaryGlow, 0.72)
                : QColor(18, 28, 48, dark ? 52 : (frosted ? 26 : 22));
            drawGlassShadow(p, box, r, shadowColor, glow * (1.0 - press));
            drawSdfLiquidRefraction(p, this, pane, box, r, frosted ? 0.55 : 1.0,
                                    pane && pane->translucent()
                                        ? (frosted ? 0.30 : 0.60)
                                        : (frosted ? 0.46 : 0.90));
        } else if (glow > 0.001) {
            const QColor hoverShadow = primary
                ? scaleAlpha(c.primaryGlow, 0.55 * glow)
                : QColor(18, 28, 48, qRound((dark ? 42 : 20) * glow));
            drawGlassShadow(p, box, r, hoverShadow, glow * (1.0 - press));
        }

        if (primary) {
            const qreal fillScale = nativeGlass ? (frosted ? 0.42 : 0.24) : (frosted ? 0.90 : 0.80);
            QLinearGradient glaze(box.topLeft(), box.bottomLeft());
            glaze.setColorAt(0.0, withAlpha(c.primaryTop, qRound(235 * fillScale)));
            glaze.setColorAt(1.0, withAlpha(c.primaryBottom, qRound(244 * fillScale)));
            p.setPen(Qt::NoPen);
            p.setBrush(glaze);
            p.drawRoundedRect(box, r, r);
        } else if (!nativeGlass) {
            QLinearGradient fill(box.topLeft(), box.bottomLeft());
            if (frosted) {
                fill.setColorAt(0.0, dark ? QColor(64, 72, 88, 168) : QColor(255, 255, 255, 196));
                fill.setColorAt(1.0, dark ? QColor(50, 58, 74, 158) : QColor(246, 249, 254, 174));
            } else {
                fill.setColorAt(0.0, dark ? QColor(255, 255, 255, 38) : QColor(255, 255, 255, 146));
                fill.setColorAt(0.50, dark ? QColor(255, 255, 255, 18) : QColor(255, 255, 255, 92));
                fill.setColorAt(1.0, dark ? QColor(255, 255, 255, 28) : QColor(255, 255, 255, 124));
            }
            p.setPen(Qt::NoPen);
            p.setBrush(fill);
            p.drawRoundedRect(box, r, r);
        } else if (frosted) {
            QLinearGradient veil(box.topLeft(), box.bottomLeft());
            veil.setColorAt(0.0, dark ? QColor(255, 255, 255, 24) : QColor(255, 255, 255, 86));
            veil.setColorAt(1.0, dark ? QColor(255, 255, 255, 12) : QColor(246, 249, 254, 62));
            p.setPen(Qt::NoPen);
            p.setBrush(veil);
            p.drawRoundedRect(box, r, r);
        }

        drawLiquidGlassOptics(p, box, r, focal, glow, dark, primary, nativeGlass, frosted);

        if (press > 0.001) {
            p.setPen(Qt::NoPen);
            p.setBrush(dark ? QColor(0, 0, 0, qRound(30 * press))
                            : QColor(18, 28, 48, qRound((primary ? 26 : 20) * press)));
            p.drawRoundedRect(box, r, r);
        }
        p.restore();
    }

    if (hasFocus()) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(c.focus, 1.5));
        p.drawRoundedRect(box, r, r);
    }

    QStyleOptionButton label;
    initStyleOption(&label);
    label.state &= ~(QStyle::State_Sunken | QStyle::State_MouseOver);
    if (primary) {
        const QColor iconColor = isEnabled() ? QColor(255, 255, 255, 246) : QColor(255, 255, 255, 175);
        label.palette.setColor(QPalette::ButtonText, iconColor);
        if (!label.icon.isNull())
            label.icon = tintedIcon(label.icon, label.iconSize, devicePixelRatioF(), iconColor);
    } else if (danger && isEnabled()) {
        label.palette.setColor(QPalette::ButtonText, c.danger);
    } else {
        label.palette.setColor(QPalette::ButtonText, isEnabled() ? c.ink : c.disabled);
    }
    style()->drawControl(QStyle::CE_PushButtonLabel, &label, &p, this);
}

GlassSwitch::GlassSwitch(const QString &label) : QCheckBox(label) {
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_Hover);
    setAttribute(Qt::WA_MacShowFocusRect, false);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    connect(this, &QCheckBox::toggled, this, [this](bool on) {
        progress_.target = on ? 1.0 : 0.0;
        if (!isVisible() || highContrast() || !settingsMotionAllowed()) {
            progress_.snap(progress_.target);
            update();
        } else {
            wakePhysics();
        }
    });
    connect(this, &QAbstractButton::pressed, this, [this] {
        squash_.target = 1.0;
        wakePhysics();
    });
    connect(this, &QAbstractButton::released, this, [this] {
        squash_.target = 0.0;
        wakePhysics();
    });
}

GlassSwitch::~GlassSwitch() {
    if (auto *clock = SpringClock::instance(false)) clock->remove(this);
}

void GlassSwitch::wakePhysics() {
    if (!settingsMotionAllowed() || highContrast()) {
        progress_.snap(progress_.target);
        squash_.snap(squash_.target);
        update();
        return;
    }
    if (physicsActive_) return;
    if (auto *clock = SpringClock::instance()) {
        physicsActive_ = true;
        clock->add(this, [this](qreal dt) {
            stepPhysics(dt);
            return physicsActive_;
        });
    }
}

void GlassSwitch::stepPhysics(qreal dt) {
    bool active = false;
    active |= progress_.step(dt, 0.002);
    active |= squash_.step(dt, 0.002);
    physicsActive_ = active;
    update();
}

QSize GlassSwitch::sizeHint() const {
    return QSize(fontMetrics().horizontalAdvance(text()) + 56, qMax(28, fontMetrics().height() + 4))
        .expandedTo(QCheckBox::sizeHint());
}

bool GlassSwitch::event(QEvent *event) {
    if (event->type() == QEvent::HoverEnter) {
        hovered_ = true;
        update();
    } else if (event->type() == QEvent::HoverLeave) {
        hovered_ = false;
        update();
    }
    return QCheckBox::event(event);
}

void GlassSwitch::paintEvent(QPaintEvent *event) {
    if (highContrast()) {
        QCheckBox::paintEvent(event);
        return;
    }
    const auto *pane = findGlassPane(this);
    const GlassStyle glassStyle = pane ? pane->glassStyle() : GlassStyle::Crystal;
    const auto c = currentThemeColors(glassStyle);
    const bool dark = darkMode();

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) p.setOpacity(0.55);
    const auto labelRect = QStyle::visualRect(layoutDirection(), rect(), rect().adjusted(0, 0, -50, 0));
    p.setPen(c.ink);
    p.drawText(labelRect, Qt::AlignLeading | Qt::AlignVCenter, text());

    qreal t = std::clamp(progress_.value, 0.0, 1.0);
    const qreal sq = std::clamp(squash_.value, 0.0, 1.0);
    const QRectF track = QStyle::visualRect(layoutDirection(), rect(),
                                           QRect(width() - 42, (height() - 23) / 2, 40, 23));
    const qreal trackRadius = track.height() * 0.5;

    const bool hoverOn = hovered_ && isEnabled();
    p.setPen(hasFocus() ? QPen(c.focus, 1.5)
                        : QPen(dark ? QColor(255, 255, 255, hoverOn ? 64 : 34)
                                    : QColor(15, 23, 42, hoverOn ? 44 : 24), 1.0));
    p.setBrush(dark ? QColor(255, 255, 255, hoverOn ? 54 : 36)
                    : QColor(15, 23, 42, hoverOn ? 40 : 30));
    p.drawRoundedRect(track, trackRadius, trackRadius);

    if (t > 0.001) {
        p.setPen(Qt::NoPen);
        p.setBrush(withAlpha(c.accentStart, qRound(236 * t)));
        p.drawRoundedRect(track, trackRadius, trackRadius);

        QLinearGradient trackShine(track.topLeft(), track.bottomLeft());
        trackShine.setColorAt(0.0, QColor(255, 255, 255, qRound(38 * t)));
        trackShine.setColorAt(0.55, Qt::transparent);
        p.setBrush(trackShine);
        p.drawRoundedRect(track, trackRadius, trackRadius);
    }

    if (isRightToLeft()) t = 1.0 - t;
    const qreal velocityStretch = qMin(3.2, std::abs(progress_.velocity) * 0.45);
    const qreal knobWidth = 18.0 + 4.0 * sq + velocityStretch;
    const qreal knobHeight = 18.0 - 0.8 * sq;
    const QRectF thumb(track.left() + 2.5 + t * (track.width() - 5.0 - knobWidth),
                       track.top() + (track.height() - knobHeight) * 0.5, knobWidth, knobHeight);
    const qreal thumbRadius = knobHeight * 0.5;
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(12, 22, 40, dark ? 72 : 38));
    p.drawRoundedRect(thumb.translated(0, 1.2), thumbRadius, thumbRadius);

    QLinearGradient knobFill(thumb.topLeft(), thumb.bottomLeft());
    knobFill.setColorAt(0.0, QColor("#ffffff"));
    knobFill.setColorAt(1.0, QColor("#eef3fa"));
    p.setBrush(knobFill);
    p.drawRoundedRect(thumb, thumbRadius, thumbRadius);
}

ScopeBar::ScopeBar(QButtonGroup &group, QWidget *parent, int current, const QStringList &labels)
    : QFrame(parent) {
    setObjectName("scope");
    setAttribute(Qt::WA_Hover);
    setMouseTracking(true);
    connect(&group, &QButtonGroup::buttonToggled, this, [this](QAbstractButton *button, bool on) {
        if (!on) return;
        const bool animate = selected_ && initialized_ && isVisible() && !highContrast() && settingsMotionAllowed();
        selected_ = button;
        targetSelected(animate);
        selectedHover_.target = (hovered_ == selected_) ? 1.0 : 0.0;
        itemHover_.target = (hovered_ && hovered_ != selected_) ? 1.0 : 0.0;
        wakePhysics();
    });
    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(4, 4, 4, 4);
    row->setSpacing(2);
    for (int i = 0; i < labels.size(); ++i) {
        auto *button = new QPushButton(labels.at(i), this);
        button->setAutoDefault(false);
        button->setCheckable(true);
        button->setAttribute(Qt::WA_Hover);
        button->setMouseTracking(true);
        button->setAttribute(Qt::WA_MacShowFocusRect, false);
        button->installEventFilter(this);
        group.addButton(button, i);
        row->addWidget(button, 1);
        button->setChecked(i == current);
    }
}

ScopeBar::~ScopeBar() {
    if (auto *clock = SpringClock::instance(false)) clock->remove(this);
}

void ScopeBar::snapToSelected() {
    if (!selected_ || selected_->geometry().isEmpty()) return;
    const QRectF g = selected_->geometry();
    leftEdge_.snap(g.left());
    rightEdge_.snap(g.right());
    initialized_ = true;
}

void ScopeBar::targetSelected(bool animate) {
    if (!selected_ || selected_->geometry().isEmpty()) return;
    const QRectF g = selected_->geometry();
    if (!animate || !initialized_) {
        snapToSelected();
        update();
        if (auto *pane = findGlassPane(this)) {
            if (pane->hasNativeGlass(this)) pane->notifyGlassMotion();
        }
        return;
    }
    // Dual-spring liquid droplet physics: leading edge dashes ahead while trailing edge stretches and snaps in.
    const bool movingRight = g.left() >= leftEdge_.value;
    if (movingRight) {
        rightEdge_.stiffness = 440.0;
        rightEdge_.damping = 28.0;
        leftEdge_.stiffness = 225.0;
        leftEdge_.damping = 23.0;
    } else {
        leftEdge_.stiffness = 440.0;
        leftEdge_.damping = 28.0;
        rightEdge_.stiffness = 225.0;
        rightEdge_.damping = 23.0;
    }
    leftEdge_.target = g.left();
    rightEdge_.target = g.right();
    wakePhysics();
}

void ScopeBar::wakePhysics() {
    if (!settingsMotionAllowed() || highContrast()) {
        if (selected_ && !selected_->geometry().isEmpty()) snapToSelected();
        selectedHover_.snap(selectedHover_.target);
        itemHover_.snap(itemHover_.target);
        pressSpring_.snap(pressSpring_.target);
        update();
        if (auto *pane = findGlassPane(this)) {
            if (pane->hasNativeGlass(this)) pane->notifyGlassMotion();
        }
        return;
    }
    if (physicsActive_) return;
    if (auto *clock = SpringClock::instance()) {
        physicsActive_ = true;
        clock->add(this, [this](qreal dt) {
            stepPhysics(dt);
            return physicsActive_;
        });
    }
}

void ScopeBar::stepPhysics(qreal dt) {
    bool active = false;
    if (initialized_) {
        active |= leftEdge_.step(dt, 0.08);
        active |= rightEdge_.step(dt, 0.08);
    }
    active |= selectedHover_.step(dt, 0.002);
    active |= itemHover_.step(dt, 0.002);
    active |= pressSpring_.step(dt, 0.002);
    physicsActive_ = active;
    update();
    if (auto *pane = findGlassPane(this)) {
        if (pane->hasNativeGlass(this)) pane->notifyGlassMotion();
    }
}

QRectF ScopeBar::activeLensRect() const {
    if (!selected_) return {};
    const QRectF target = selected_->geometry();
    if (target.isEmpty()) return {};
    const qreal l = initialized_ ? leftEdge_.value : target.left();
    const qreal r = initialized_ ? rightEdge_.value : target.right();
    QRectF lens(qMin(l, r), target.top(), qMax(12.0, std::abs(r - l)), target.height());

    // Volume-preserving subtle vertical squash during rapid horizontal liquid stretch.
    const qreal stretch = qMax(0.0, lens.width() - target.width());
    const qreal dy = qMin(2.0, stretch * 0.036);
    const qreal press = std::clamp(pressSpring_.value, 0.0, 1.0);
    lens.adjust(1.2 * press, dy + 0.7 * press, -1.2 * press, -dy - 0.7 * press);
    lens = lens.intersected(QRectF(rect()).adjusted(2.0, 2.0, -2.0, -2.0));
    return lens.adjusted(0.5, 0.5, -0.5, -0.5);
}

bool ScopeBar::eventFilter(QObject *object, QEvent *event) {
    if (auto *button = qobject_cast<QAbstractButton *>(object)) {
        const auto type = event->type();
        if ((type == QEvent::HoverEnter || type == QEvent::HoverMove) && button->isEnabled() && !highContrast()) {
            const QPointF local = static_cast<QHoverEvent *>(event)->position();
            const QPointF mapped = QPointF(button->pos()) + local;
            const bool changedTarget = hovered_ != button;
            hovered_ = button;
            if (changedTarget || (mapped - hoverPos_).manhattanLength() >= 1.2) {
                hoverPos_ = mapped;
                if (changedTarget) {
                    selectedHover_.target = (button == selected_) ? 1.0 : 0.0;
                    itemHover_.target = (button != selected_) ? 1.0 : 0.0;
                    wakePhysics();
                }
                update();
            }
        } else if (type == QEvent::HoverLeave) {
            if (hovered_ == button) {
                hovered_.clear();
                pressed_ = false;
                selectedHover_.target = 0.0;
                itemHover_.target = 0.0;
                pressSpring_.target = 0.0;
                wakePhysics();
            }
        } else if (type == QEvent::MouseButtonPress && button->isEnabled()) {
            pressed_ = true;
            if (button == selected_) {
                pressSpring_.target = 1.0;
                wakePhysics();
            }
        } else if (type == QEvent::MouseButtonRelease) {
            pressed_ = false;
            pressSpring_.target = 0.0;
            wakePhysics();
        }
    }
    return QFrame::eventFilter(object, event);
}

void ScopeBar::resizeEvent(QResizeEvent *event) {
    QFrame::resizeEvent(event);
    snapToSelected();
    if (auto *pane = findGlassPane(this)) {
        if (pane->hasNativeGlass(this)) pane->notifyGlassMotion();
    }
}

void ScopeBar::paintEvent(QPaintEvent *event) {
    QFrame::paintEvent(event);
    if (highContrast()) return;
    if (!initialized_ && selected_ && !selected_->geometry().isEmpty()) snapToSelected();

    const auto *pane = findGlassPane(this);
    const GlassStyle glassStyle = pane ? pane->glassStyle() : GlassStyle::Crystal;
    const bool frosted = glassStyle == GlassStyle::Frosted;
    const bool nativeGlass = pane && pane->hasNativeGlass(this);
    const bool dark = darkMode();
    const auto c = currentThemeColors(glassStyle);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    const QRectF lens = selected_ ? activeLensRect() : QRectF();
    const qreal radius = lens.height() * 0.5;

    // 1. Quiet, recessed trough; cut out active native-glass droplet so trough never dims live NSGlassEffectView.
    const QRectF trough = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const qreal troughRadius = trough.height() * 0.5;
    painter.save();
    if (nativeGlass && !lens.isEmpty()) {
        QPainterPath troughPath;
        troughPath.addRoundedRect(trough, troughRadius, troughRadius);
        QPainterPath dropletHole;
        dropletHole.addRoundedRect(lens, radius, radius);
        painter.setClipPath(troughPath.subtracted(dropletHole), Qt::IntersectClip);
    }
    painter.setBrush(c.track);
    painter.setPen(QPen(dark ? QColor(255, 255, 255, 28) : QColor(42, 58, 92, 22), 1.0));
    painter.drawRoundedRect(trough, troughRadius, troughRadius);
    painter.restore();

    // 2. Soft pre-selection mist bubble when hovering an unselected segment.
    const qreal idleHover = std::clamp(itemHover_.value, 0.0, 1.0);
    if (hovered_ && hovered_ != selected_ && idleHover > 0.002) {
        const QRectF preview = QRectF(hovered_->geometry()).adjusted(1.0, 1.0, -1.0, -1.0);
        const qreal pr = preview.height() * 0.5;
        painter.save();
        painter.setPen(QPen(QColor(255, 255, 255, qRound((dark ? 44 : 142) * idleHover)), 0.9));
        painter.setBrush(QColor(255, 255, 255, qRound((dark ? 22 : 66) * idleHover)));
        painter.drawRoundedRect(preview, pr, pr);
        QRadialGradient shimmer(hoverPos_, qMax(preview.width() * 0.5, preview.height() * 1.4));
        shimmer.setColorAt(0.0, QColor(255, 255, 255, qRound((dark ? 36 : 82) * idleHover)));
        shimmer.setColorAt(1.0, Qt::transparent);
        painter.setPen(Qt::NoPen);
        painter.setBrush(shimmer);
        painter.drawRoundedRect(preview, pr, pr);
        painter.restore();
    }

    if (!selected_ || lens.isEmpty()) return;

    // 3. Floating Liquid Glass selected droplet (hardware NSGlassEffectView on macOS 26, SDF lens on Qt fallback).
    const qreal hover = std::clamp(selectedHover_.value, 0.0, 1.0);
    const QPointF focal = hover > 0.001 ? hoverPos_ : QPointF(lens.center().x(), lens.top());

    if (!nativeGlass) {
        drawGlassShadow(painter, lens, radius,
                        QColor(18, 28, 48, dark ? 56 : (frosted ? 26 : 22)), hover);
        drawSdfLiquidRefraction(painter, this, pane, lens, radius, frosted ? 0.6 : 1.12,
                                pane && pane->translucent()
                                    ? (frosted ? 0.30 : 0.64)
                                    : (frosted ? 0.48 : 0.92));

        QLinearGradient body(lens.topLeft(), lens.bottomLeft());
        if (frosted) {
            if (dark) {
                body.setColorAt(0.0, QColor(88, 96, 114, 178));
                body.setColorAt(1.0, QColor(72, 80, 96, 166));
            } else {
                body.setColorAt(0.0, QColor(255, 255, 255, 206));
                body.setColorAt(1.0, QColor(246, 249, 254, 184));
            }
        } else {
            if (dark) {
                body.setColorAt(0.0, QColor(255, 255, 255, 48));
                body.setColorAt(0.52, QColor(255, 255, 255, 24));
                body.setColorAt(1.0, QColor(255, 255, 255, 36));
            } else {
                body.setColorAt(0.0, QColor(255, 255, 255, 148));
                body.setColorAt(0.52, QColor(255, 255, 255, 92));
                body.setColorAt(1.0, QColor(255, 255, 255, 126));
            }
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(body);
        painter.drawRoundedRect(lens, radius, radius);
    } else if (hover > 0.001) {
        drawGlassShadow(painter, lens, radius, QColor(18, 28, 48, qRound((dark ? 40 : 18) * hover)), hover);
    }

    drawLiquidGlassOptics(painter, lens, radius, focal, hover, dark, false, nativeGlass, frosted);
}
} // namespace boot
