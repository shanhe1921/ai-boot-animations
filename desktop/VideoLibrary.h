// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QStringList>
#include <atomic>

namespace boot {
struct Library {
    QList<QFileInfo> files;
    QString status;
    QHash<QString, qint64> directories;
    bool watchLimit = false;
};

#ifdef Q_OS_WIN
constexpr auto videoPathCase = Qt::CaseInsensitive;
#else
constexpr auto videoPathCase = Qt::CaseSensitive;
#endif

// Only the application's own default may be created. Resolve custom paths off the GUI thread.
QString prepareVideoDirectory(const QString &folder);
Library readLibrary(const QString &folder, const std::atomic_bool &cancelled);
bool inLibrary(const QString &folder, const QFileInfo &file);
} // namespace boot
