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
#include <QVariantAnimation>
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
    qreal pressProgress() const { return qMax(0., -depth_.currentValue().toReal()); }
    qreal hoverProgress() const { return qMax(0., depth_.currentValue().toReal()); }
protected:
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
private:
    void animateTo(qreal target);
    QPointF highlight_;
    QVariantAnimation depth_;
};

class GlassSwitch final : public QCheckBox {
public:
    explicit GlassSwitch(const QString &label);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }
protected:
    bool event(QEvent *event) override;
    bool hitButton(const QPoint &point) const override { return rect().contains(point); }
    void paintEvent(QPaintEvent *event) override;
private:
    bool hovered_ = false;
    QVariantAnimation transition_;
};

// The buttons retain native keyboard, focus and accessibility handling.
class ScopeBar final : public QFrame {
public:
    ScopeBar(QButtonGroup &group, QWidget *parent, int current,
             const QStringList &labels = {"Codex", "Antigravity", "两者"});
    QRectF activeLensRect() const;
    qreal selectedHoverProgress() const { return selectedHover_.currentValue().toReal(); }
protected:
    bool eventFilter(QObject *object, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
private:
    void animateHover(QVariantAnimation &anim, qreal target);
    QPointer<QAbstractButton> selected_;
    QPointer<QAbstractButton> hovered_;
    QPointF hoverPos_;
    bool pressed_ = false;
    QVariantAnimation slide_;
    QVariantAnimation selectedHover_;
    QVariantAnimation itemHover_;
};
} // namespace boot
