// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QString>
#include <functional>

class QWidget;

namespace boot {
void openWorkshop(QWidget *parent, const QString &dataDir, const QString &videoDir,
                  std::function<bool(const QString &)> apply);
}
