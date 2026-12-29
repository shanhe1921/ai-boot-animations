// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QByteArray>
#include <QString>

namespace boot::workshop {
struct Session {
    QString account;
    QByteArray configuration;
    bool valid() const;
};

bool validAccount(const QString &value);
bool loadSession(const QString &dataDir, Session &session);
bool saveSession(const QString &dataDir, const Session &session);
bool clearSession(const QString &dataDir);
}
