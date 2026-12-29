// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "Controller.h"
#include <QDialog>
#include <QWidget>

namespace boot {
QWidget *createSettingsWindow(Controller &controller);
QDialog *openGallery(QWidget *parent, Controller &controller, int scope);
Selection selectedApps(int scope);
} // namespace boot
