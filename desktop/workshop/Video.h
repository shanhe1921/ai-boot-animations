// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <QString>
#include <QTemporaryDir>
#include <atomic>
#include <memory>

namespace boot::workshop {
struct Video {
    QString path;
    QString error;
};

// Keep the private work area alive until both the helper and the import worker finish.
class DownloadJob {
public:
    DownloadJob(QString directory, QString item);
    ~DownloadJob();

    // A cache miss with no error means the helper can start in temporaryDirectory().
    Video prepare(const std::atomic_bool &cancelled);
    Video install(const std::atomic_bool &cancelled) const;
    const QTemporaryDir &temporaryDirectory() const { return *temporary; }

private:
    QString root;
    const QString key;
    std::unique_ptr<QTemporaryDir> temporary;
    QString ownershipFile;
    bool ownsTemporaryDirectory() const;
};
}
