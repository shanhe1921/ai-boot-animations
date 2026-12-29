// SPDX-License-Identifier: GPL-3.0-only
#include "GalleryView.h"
#include "GlassPane.h"
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QStyle>
#include <QStyleOptionViewItem>

namespace boot {
void PosterView::setFrame(const QImage &image, const QString &message) {
    frame_ = image;
    message_ = message;
    setAccessibleName(message.isEmpty() ? QString("视频封面") : message);
    update();
}

void PosterView::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    const bool dark = darkMode();
    const QRectF bounds = QRectF(rect()).adjusted(.5, .5, -.5, -.5);
    QPainterPath mask;
    mask.addRoundedRect(bounds, 16, 16);
    QLinearGradient matte(bounds.topLeft(), bounds.bottomRight());
    matte.setColorAt(0, dark ? QColor("#1b2232") : QColor("#222a3a"));
    matte.setColorAt(1, QColor("#0e131e"));
    painter.fillPath(mask, matte);
    if (frame_.isNull()) {
        painter.setPen(QColor("#e4ecf9"));
        painter.drawText(rect().adjusted(20, 10, -20, -10), Qt::AlignCenter | Qt::TextWordWrap, message_);
    } else {
        painter.setClipPath(mask);
        const auto size = QSizeF(frame_.size()).scaled(bounds.size(), Qt::KeepAspectRatio);
        QRectF target(QPointF(), size);
        target.moveCenter(bounds.center());
        painter.drawImage(target, frame_);
        painter.setClipping(false);
    }
    QLinearGradient rim(bounds.topLeft(), bounds.bottomLeft());
    rim.setColorAt(0.0, QColor(255, 255, 255, dark ? 72 : 126));
    rim.setColorAt(0.5, QColor(255, 255, 255, dark ? 18 : 30));
    rim.setColorAt(1.0, QColor(210, 224, 248, dark ? 44 : 68));
    painter.setPen(QPen(QBrush(rim), 1));
    painter.drawPath(mask);
}

QSize WallpaperDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const {
    return {240, qMax(80, option.fontMetrics.height() * 3 + 22)};
}

void WallpaperDelegate::paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &index) const {
    const bool contrast = highContrast();
    const bool dark = darkMode();
    const auto *pane = findGlassPane(o.widget);
    const GlassStyle style = pane ? pane->glassStyle() : GlassStyle::Frosted;
    const auto c = currentThemeColors(style);

    const bool selected = o.state.testFlag(QStyle::State_Selected);
    const bool focused = o.state.testFlag(QStyle::State_HasFocus);
    const bool hovered = o.state.testFlag(QStyle::State_MouseOver);
    const auto ink = contrast && selected ? o.palette.highlightedText().color()
                                          : (contrast ? o.palette.text().color() : c.ink);
    const auto secondary = contrast ? ink : c.muted;
    const auto active = contrast ? ink : c.accentSoft;
    const auto pending = contrast ? ink : c.secondaryAccent;
    const QRect bounds = o.rect.adjusted(2, 3, -2, -3);
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setClipRect(o.rect, Qt::IntersectClip);
    if (selected || hovered || focused) {
        if (contrast) {
            p->setBrush(selected ? o.palette.highlight() : o.palette.base());
            p->setPen(focused ? QPen(ink, 1.5) : QPen(ink, 1.0));
        } else {
            QColor wash = selected ? c.accentStart : (dark ? QColor(255, 255, 255) : QColor(15, 23, 42));
            wash.setAlpha(selected ? (dark ? 62 : 44) : (dark ? 18 : 14));
            p->setBrush(wash);

            QLinearGradient edge(bounds.topLeft(), bounds.bottomLeft());
            edge.setColorAt(0.0, QColor(255, 255, 255, selected ? (dark ? 78 : 180) : (dark ? 28 : 84)));
            edge.setColorAt(1.0, QColor(255, 255, 255, selected ? (dark ? 26 : 62) : (dark ? 12 : 28)));
            p->setPen(focused ? QPen(c.focus, 1.5) : QPen(QBrush(edge), 1.0));
        }
        p->drawRoundedRect(bounds, 14, 14);
    }
    const int thumbWidth = bounds.width() < 330 ? 76 : 96;
    const int thumbHeight = qRound(thumbWidth * 9. / 16.);
    const auto thumbnail = QStyle::visualRect(o.direction, bounds,
        QRect(bounds.left() + 10, bounds.center().y() - thumbHeight / 2, thumbWidth, thumbHeight));
    const auto textRect = QStyle::visualRect(o.direction, bounds, bounds.adjusted(thumbWidth + 22, 0, -11, 0));
    QPainterPath clip;
    clip.addRoundedRect(thumbnail, 9, 9);
    p->fillPath(clip, QColor(42, 54, 78, dark ? 64 : 30));
    const auto pixmap = index.data(Qt::DecorationRole).value<QPixmap>();
    if (!pixmap.isNull()) {
        p->save();
        p->setClipPath(clip, Qt::IntersectClip);
        p->setRenderHint(QPainter::SmoothPixmapTransform);
        QRect cover(QPoint(), pixmap.size().scaled(thumbnail.size(), Qt::KeepAspectRatioByExpanding));
        cover.moveCenter(thumbnail.center());
        p->drawPixmap(cover, pixmap);
        p->restore();
    }
    p->setBrush(Qt::NoBrush);
    p->setPen(QPen(contrast ? ink : QColor(255, 255, 255, selected ? (dark ? 118 : 178) : (dark ? 48 : 88)), 1));
    p->drawPath(clip);
    if (selected && !contrast) {
        const auto marker = QStyle::visualRect(o.direction, bounds,
            QRect(bounds.left() + 3, bounds.center().y() - 12, 3, 24));
        p->setPen(Qt::NoPen);
        p->setBrush(c.accentStart);
        p->drawRoundedRect(marker, 1.5, 1.5);
    }
    const auto saved = index.data(Active).toString();
    const auto draft = index.data(Pending).toString();
    const int line = o.fontMetrics.height() + 2;
    const int lines = !saved.isEmpty() && !draft.isEmpty() ? 3 : 2;
    QRect row(textRect.left(), textRect.center().y() - lines * line / 2, textRect.width(), line);
    const auto drawLine = [&](const QString &s, const QColor &color, Qt::TextElideMode elide) {
        p->setPen(color);
        p->drawText(row, Qt::AlignLeading | Qt::AlignVCenter, p->fontMetrics().elidedText(s, elide, row.width()));
        row.translate(0, line);
    };
    auto title = o.font;
    title.setWeight(QFont::DemiBold);
    p->setFont(title);
    drawLine(index.data().toString(), ink, Qt::ElideMiddle);
    auto detail = o.font;
    if (detail.pointSizeF() > 10) detail.setPointSizeF(detail.pointSizeF() - 1);
    p->setFont(detail);
    if (saved.isEmpty() && draft.isEmpty()) drawLine(index.data(FileSize).toString(), secondary, Qt::ElideRight);
    if (!saved.isEmpty()) drawLine(saved, active, Qt::ElideRight);
    if (!draft.isEmpty()) drawLine(draft, pending, Qt::ElideRight);
    p->restore();
}
} // namespace boot
