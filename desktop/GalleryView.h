// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <QImage>
#include <QStyledItemDelegate>
#include <QWidget>

namespace boot {
class PosterView final : public QWidget {
public:
    void setFrame(const QImage &image, const QString &message = {});
protected:
    void paintEvent(QPaintEvent *) override;
private:
    QImage frame_;
    QString message_;
};

class WallpaperDelegate final : public QStyledItemDelegate {
public:
    enum Role { FileSize = Qt::UserRole + 1, Active, Pending };
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};
} // namespace boot
