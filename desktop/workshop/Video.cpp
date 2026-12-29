// SPDX-License-Identifier: GPL-3.0-only
#include "Video.h"
#include "../Settings.h"
#include "../VideoLibrary.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryFile>
#include <utility>

namespace boot::workshop {
namespace {
const QString noVideo = QStringLiteral("作品中没有找到可播放的原始 MP4。");
const QString saveError = QStringLiteral("无法保存 MP4，请检查下载目录和可用空间。");
const QString directoryError = QStringLiteral("视频保存目录不可用，请检查磁盘连接和目录权限，或在设置中重新选择。");
const QString conflict = QStringLiteral("壁纸库中存在同名目录或文件，已保留原内容。请检查该目录或更换保存位置。");
const QString record = QStringLiteral(".steam-workshop.json");

bool linked(const QFileInfo &file) {
    return file.isSymLink() || file.isJunction();
}

bool plainDirectory(const QString &path) {
    const QFileInfo info(path);
    return info.isAbsolute() && info.isDir() && !linked(info) &&
           info.canonicalFilePath() == QDir::cleanPath(info.absoluteFilePath());
}

// Reject links in intermediate directories too. The project comes from an untrusted archive.
QString localFile(const QDir &root, QString relative) {
    relative.replace('\\', '/');
    if (relative.contains(':') || relative.contains(QChar::Null) || !QDir::isRelativePath(relative))
        return {};
    QString path = root.absolutePath();
    for (const QString &part : relative.split('/')) {
        if (part == ".") continue;
        if (part.isEmpty() || part.endsWith('.') || part.endsWith(' '))
            return {};
        path = QDir(path).filePath(part);
        if (linked(QFileInfo(path)))
            return {};
    }
    const QFileInfo file(path);
    if (!file.isFile() || !file.canonicalFilePath().startsWith(root.canonicalPath() + '/'))
        return {};
    return file.absoluteFilePath();
}

Video findVideo(const QDir &folder) {
    if (!folder.exists() || linked(QFileInfo(folder.absolutePath())))
        return {{}, noVideo};
    const QString project = folder.filePath("project.json");
    if (QFileInfo::exists(project) || linked(QFileInfo(project))) {
        QFile file(localFile(folder, "project.json"));
        constexpr qint64 maxProjectSize = 4 * 1024 * 1024;
        if (file.fileName().isEmpty() || !file.open(QIODevice::ReadOnly) || file.size() > maxProjectSize)
            return {{}, noVideo};
        const auto object = QJsonDocument::fromJson(file.read(maxProjectSize)).object();
        if (object.value("type").toString().toLower() != "video")
            return {{}, QStringLiteral("请选择 Wallpaper Engine 中类型为「视频」的壁纸。")};
        const auto path = localFile(folder, object.value("file").toString());
        if (!path.endsWith(".mp4", Qt::CaseInsensitive))
            return {{}, noVideo};
        return {path, {}};
    }
    QDirIterator entries(folder.absolutePath(), {"*.mp4"}, QDir::Files | QDir::NoSymLinks);
    if (!entries.hasNext())
        return {{}, noVideo};
    entries.next();
    const auto path = localFile(folder, entries.fileName());
    if (entries.hasNext() || path.isEmpty())
        return {{}, noVideo};
    return {path, {}};
}

// A user-selected library may already contain a directory named like a Steam item.
QString recordedFile(const QDir &folder) {
    QFile file(localFile(folder, record));
    constexpr qint64 limit = 4096;
    if (file.fileName().isEmpty() || !file.open(QIODevice::ReadOnly) || file.size() > limit)
        return {};
    const auto entry = QJsonDocument::fromJson(file.read(limit)).object();
    const auto name = entry.value("file").toString();
    if (entry.value("item").toString() != folder.dirName() || !name.endsWith(".mp4", Qt::CaseInsensitive)
        || name.contains('/') || name.contains('\\') || name.contains(':') || name.contains(QChar::Null))
        return {};
    return name;
}
}

DownloadJob::DownloadJob(QString directory, QString item)
    : root(std::move(directory)), key(std::move(item)) {}

DownloadJob::~DownloadJob() {
    // A removable volume or a directory may have been replaced during the download.
    if (temporary && temporary->isValid() && !ownsTemporaryDirectory())
        temporary->setAutoRemove(false);
}

bool DownloadJob::ownsTemporaryDirectory() const {
    if (ownershipFile.isEmpty() || !temporary || !temporary->isValid() || !plainDirectory(temporary->path()))
        return false;
    const QFileInfo owner(ownershipFile);
    return owner.isFile() && !linked(owner) && owner.canonicalFilePath() == ownershipFile;
}

Video DownloadJob::prepare(const std::atomic_bool &cancelled) {
    if (cancelled.load()) return {{}, directoryError};
    const bool legacy = root == defaultVideoDirectory();
    root = prepareVideoDirectory(root);
    if (root.isEmpty())
        return {{}, directoryError};

    const QDir folder(QDir(root).filePath(key));
    const QFileInfo destination(folder.path());
    if (linked(destination)) return {{}, conflict};
    if (destination.exists()) {
        if (!plainDirectory(folder.path()) || !destination.isReadable())
            return {{}, conflict};
        const auto name = recordedFile(folder);
        QString cached;
        if (!name.isEmpty()) {
            const QFileInfo file(folder.filePath(name));
            if (linked(file)) return {{}, conflict};
            if (file.exists()) {
                cached = localFile(folder, name);
                if (cached.isEmpty()) return {{}, conflict};
            }
        } else if (legacy && !QFileInfo::exists(folder.filePath(record))) {
            // Earlier releases stored one MP4 without a source record in the private library.
            cached = findVideo(folder).path;
            if (cached.isEmpty() && !folder.isEmpty()) return {{}, conflict};
        } else {
            return {{}, conflict};
        }
        if (!cached.isEmpty()) {
            if (poster(cached, QSize(128, 72)).isNull())
                return {{}, QStringLiteral("已有壁纸无法读取，未覆盖原文件。请在壁纸库中检查。")};
            if (!inLibrary(root, QFileInfo(cached))) return {{}, directoryError};
            return {cached, {}};
        }
    }
    if (cancelled.load() || !plainDirectory(root)) return {{}, directoryError};
    temporary = std::make_unique<QTemporaryDir>(QDir(root).filePath(".workshop-XXXXXX"));
    if (!temporary->isValid() || !plainDirectory(temporary->path()))
        return {{}, directoryError};
    QTemporaryFile owner(temporary->filePath(".owner-XXXXXX"));
    if (!owner.open()) return {{}, directoryError};
    owner.setAutoRemove(false);
    ownershipFile = owner.fileName();
    owner.close();
    if (!ownsTemporaryDirectory()) return {{}, directoryError};
    return {};
}

Video DownloadJob::install(const std::atomic_bool &cancelled) const {
    if (cancelled.load() || !ownsTemporaryDirectory()) return {{}, directoryError};
    const QDir source(temporary->filePath("video"));
    const Video video = findVideo(source);
    if (video.path.isEmpty()) return video;
    if (cancelled.load()) return {{}, directoryError};
    if (poster(video.path, QSize(128, 72)).isNull())
        return {{}, noVideo};
    if (cancelled.load() || !ownsTemporaryDirectory() || !plainDirectory(root) || !plainDirectory(source.path()) ||
        localFile(source, source.relativeFilePath(video.path)) != video.path)
        return {{}, directoryError};

    // Stage only the selected video and its source record, on the same volume as the library.
    const QString name = QFileInfo(video.path).fileName();
    if (QFileInfo(video.path).isHidden()) return {{}, noVideo};
    const QDir ready(temporary->filePath("ready"));
    if (!QDir().mkdir(ready.path()) || !QFile::rename(video.path, ready.filePath(name)))
        return {{}, saveError};
    const QDir folder(QDir(root).filePath(key));
    const auto target = folder.filePath(name);
    const auto bytes = QJsonDocument(QJsonObject{{"item", key}, {"file", name}}).toJson(QJsonDocument::Compact);
    QFile marker(ready.filePath(record));
    if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
        marker.write(bytes) != bytes.size() || !marker.flush())
        return {{}, saveError};
    marker.close();
    if (cancelled.load() || !ownsTemporaryDirectory() || !plainDirectory(root) ||
        !plainDirectory(ready.path()) || localFile(ready, name).isEmpty())
        return {{}, directoryError};
    const QFileInfo destination(folder.path());
    if (linked(destination)) return {{}, conflict};
    if (!destination.exists()) {
        if (cancelled.load() || !QDir().rename(ready.path(), folder.path())) return {{}, saveError};
    } else {
        // Removing a wallpaper leaves its directory. Restore only the missing file.
        if (!plainDirectory(folder.path())) return {{}, conflict};
        if (root == defaultVideoDirectory() && !QFileInfo::exists(folder.filePath(record)) && folder.isEmpty()) {
            if (!marker.rename(folder.filePath(record))) return {{}, saveError};
        } else if (recordedFile(folder) != name) {
            return {{}, conflict};
        }
        if (QFileInfo::exists(target) || linked(QFileInfo(target))) return {{}, conflict};
        if (cancelled.load() || !QFile::rename(ready.filePath(name), target))
            return {{}, saveError};
    }
    if (!inLibrary(root, QFileInfo(target))) return {{}, directoryError};
    return {target, {}};
}
}
