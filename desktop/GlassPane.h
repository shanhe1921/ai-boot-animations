// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Settings.h"
#include <QCheckBox>
#include <QColor>
#include <QFrame>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <functional>

class QAbstractButton;
class QButtonGroup;

namespace boot {
enum class GlassStyle { Crystal, Frosted };

struct ThemeColors {
    QColor ink;
    QColor muted;
    QColor accent;
    QColor accentStart;
    QColor accentEnd;
    QColor accentSoft;
    QColor secondaryAccent;
    QColor danger;
    QColor focus;
    QColor disabled;
    QColor windowBase;
    QColor windowBaseBottom;
    QColor veilStart;
    QColor veilEnd;
    QColor glowA;
    QColor glowB;
    QColor glowC;
    QColor glowD;
    QColor cardTop;
    QColor cardBottom;
    QColor cardBorder;
    QColor cardTopHighlight;
    QColor line;
    QColor track;
    QColor inputSurface;
    QColor inputBorder;
    QColor primaryTop;
    QColor primaryMid;
    QColor primaryBottom;
    QColor primaryGlow;
    QColor nativeGlassTint;
    QColor nativePrimaryTint;
};

// Damped harmonic spring inspired by react-spring / Motion for fluid, interruptible UI physics.
struct Spring {
    qreal value = 0.0;
    qreal target = 0.0;
    qreal velocity = 0.0;
    qreal stiffness = 320.0;
    qreal damping = 28.0;

    void snap(qreal v) {
        value = v;
        target = v;
        velocity = 0.0;
    }
    bool step(qreal dt, qreal precision = 0.0005);
    bool settled(qreal precision = 0.0005) const;
};

bool darkMode();
bool highContrast();
ThemePalette currentThemePalette();
void setThemePalette(ThemePalette palette);
ThemeColors themeColors(ThemePalette palette, GlassStyle style, bool dark);
inline ThemeColors currentThemeColors(GlassStyle style = GlassStyle::Crystal) {
    return themeColors(currentThemePalette(), style, darkMode());
}
#ifdef Q_OS_MACOS
bool settingsMotionAllowed();
#endif

// One content layer per window. Keep native dialogs and player surfaces independent.
class GlassPane final : public QWidget {
public:
    explicit GlassPane(QWidget *parent, GlassStyle style = GlassStyle::Crystal);
    ~GlassPane() override;
    void addGlass(QWidget *control);
    void refreshBackdrop();
    void updateTheme();
    GlassStyle glassStyle() const { return style_; }
    const QImage &backdrop() const { return backdrop_; }
    bool translucent() const { return translucent_; }
    bool hasNativeGlass(const QWidget *control) const;
    void notifyGlassMotion();
protected:
    void paintEvent(QPaintEvent *) override;
#ifdef Q_OS_MACOS
    void showEvent(QShowEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;
#endif
private:
    GlassStyle style_ = GlassStyle::Crystal;
    QImage backdrop_;
    bool dark_ = false;
    bool highContrast_ = false;
    bool translucent_ = false;
    bool nativeGlass_ = false;
    QList<QPointer<QWidget>> controls_;
#ifdef Q_OS_MACOS
    std::function<void(const QImage &)> syncBackdrop_;
    std::function<void()> syncGlass_;
    bool materialInstalled_ = false;
    bool layoutQueued_ = false;
#endif
};

const GlassPane *findGlassPane(const QWidget *widget);
GlassPane *findGlassPane(QWidget *widget);

// Subtle cursor-tracking spotlight card inspired by Magic UI's MagicCard.
class GlassCard final : public QFrame {
public:
    explicit GlassCard(QWidget *parent = nullptr);
    ~GlassCard() override;
protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    void stepPhysics(qreal dt);
    void wakePhysics();
    QPointF cursor_;
    Spring spotlight_{0.0, 0.0, 0.0, 220.0, 26.0};
    bool physicsActive_ = false;
};

// Digit-by-digit rolling numeric indicator inspired by NumberFlow (barvian/number-flow).
class NumberFlowLabel final : public QWidget {
public:
    explicit NumberFlowLabel(QString suffix = QStringLiteral("%"), QWidget *parent = nullptr);
    ~NumberFlowLabel() override;
    void setValue(int value, bool animated = true);
    int value() const { return value_; }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }
protected:
    void paintEvent(QPaintEvent *event) override;
private:
    struct Digit {
        int current = 0;
        int previous = 0;
        int direction = 1;
        Spring roll{1.0, 1.0, 0.0, 380.0, 30.0};
    };
    void stepPhysics(qreal dt);
    void wakePhysics();
    QString suffix_;
    int value_ = 0;
    bool initialized_ = false;
    QList<Digit> digits_;
    bool physicsActive_ = false;
};

class VideoLabel final : public QLabel {
public:
    VideoLabel();
    void setVideoText(const QString &value);
protected:
    void resizeEvent(QResizeEvent *event) override;
private:
    QString fullText_;
};

class GlassButton final : public QPushButton {
public:
    explicit GlassButton(const QString &text);
    GlassButton(const QString &text, QIcon::ThemeIcon icon);
    ~GlassButton() override;
    qreal pressProgress() const { return press_.value; }
    qreal hoverProgress() const { return hover_.value; }
    QPointF magneticOffset() const { return QPointF(offsetX_.value, offsetY_.value); }
protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    void stepPhysics(qreal dt);
    void wakePhysics();
    void updateMagneticTarget(const QPointF &pos);
    QPointF highlight_;
    Spring hover_{0.0, 0.0, 0.0, 260.0, 27.0};
    Spring press_{0.0, 0.0, 0.0, 520.0, 32.0};
    Spring offsetX_{0.0, 0.0, 0.0, 280.0, 24.0};
    Spring offsetY_{0.0, 0.0, 0.0, 280.0, 24.0};
    bool physicsActive_ = false;
};

class GlassSwitch final : public QCheckBox {
public:
    explicit GlassSwitch(const QString &label);
    ~GlassSwitch() override;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }
protected:
    bool event(QEvent *event) override;
    bool hitButton(const QPoint &point) const override { return rect().contains(point); }
    void paintEvent(QPaintEvent *event) override;
private:
    void stepPhysics(qreal dt);
    void wakePhysics();
    bool hovered_ = false;
    Spring progress_{0.0, 0.0, 0.0, 340.0, 26.0};
    Spring squash_{0.0, 0.0, 0.0, 420.0, 28.0};
    bool physicsActive_ = false;
};

// The buttons retain native keyboard, focus and accessibility handling.
// Uses dual-edge springs (leading faster than trailing) for authentic liquid droplet morphing.
class ScopeBar final : public QFrame {
public:
    ScopeBar(QButtonGroup &group, QWidget *parent, int current,
             const QStringList &labels = {"Codex", "Antigravity", "两者"});
    ~ScopeBar() override;
    QRectF activeLensRect() const;
    qreal selectedHoverProgress() const { return selectedHover_.value; }
protected:
    bool eventFilter(QObject *object, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
private:
    void stepPhysics(qreal dt);
    void wakePhysics();
    void snapToSelected();
    void targetSelected(bool animate);
    QPointer<QAbstractButton> selected_;
    QPointer<QAbstractButton> hovered_;
    QPointF hoverPos_;
    bool pressed_ = false;
    bool initialized_ = false;
    Spring leftEdge_{0.0, 0.0, 0.0, 340.0, 27.0};
    Spring rightEdge_{0.0, 0.0, 0.0, 340.0, 27.0};
    Spring selectedHover_{0.0, 0.0, 0.0, 250.0, 26.0};
    Spring itemHover_{0.0, 0.0, 0.0, 260.0, 26.0};
    Spring pressSpring_{0.0, 0.0, 0.0, 480.0, 30.0};
    bool physicsActive_ = false;
};
} // namespace boot
