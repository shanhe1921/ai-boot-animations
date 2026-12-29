// SPDX-License-Identifier: GPL-3.0-only
#include "VideoLibrary.h"
#include "Settings.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirListing>
#include <QLocale>
#include <QQueue>
#include <algorithm>
#include <limits>
#include <utility>

namespace boot {
namespace {
constexpr int maxVideos = 5000;
constexpr int maxDirectories = 4096;
constexpr int maxEntries = 100000;
constexpr int maxWatches = 128;

struct VideoEntry {
    QFileInfo file;
    qint64 modified;
};

bool reservedPath(const QString &path) {
#ifdef Q_OS_MACOS
    return path.endsWith(".app", Qt::CaseInsensitive) || path.contains(".app/", Qt::CaseInsensitive);
#else
    // Keep legacy assets left beside an upgraded executable out of the trash action.
    static const auto assets = QCoreApplication::applicationDirPath() + "/assets";
    return path.compare(assets, videoPathCase) == 0 || path.startsWith(assets + '/', videoPathCase);
#endif
}

// The selected directory may itself be inside an unfinished Steam download.
QString libraryRoot(const QString &folder) {
    const QFileInfo root(folder);
    if (!root.isAbsolute() || !root.isNativePath() || root.isSymLink() || root.isJunction()
        || !root.isDir() || !root.isReadable())
        return {};
    const auto path = root.canonicalFilePath();
    if (path.contains("/.workshop-", Qt::CaseInsensitive) || reservedPath(path)
        || path.compare(root.absoluteFilePath(), videoPathCase) != 0)
        return {};
    return path;
}

bool contained(const QString &root, const QFileInfo &entry) {
    const auto path = entry.absoluteFilePath();
    // A drive root (C:/) and the POSIX root already include their separator.
    if (path.size() <= root.size() || !path.startsWith(root, videoPathCase)
        || (!root.endsWith('/') && path.at(root.size()) != '/'))
        return false;
    return !reservedPath(path) && !entry.isSymLink() && !entry.isJunction()
        && entry.canonicalFilePath().compare(path, videoPathCase) == 0;
}
}

QString prepareVideoDirectory(const QString &folder) {
    const auto path = QDir::cleanPath(QDir::fromNativeSeparators(folder));
    if (path == defaultVideoDirectory() && !QFileInfo::exists(path) && !QDir().mkpath(path))
        return {};
    return libraryRoot(path);
}

bool inLibrary(const QString &folder, const QFileInfo &file) {
    const auto root = libraryRoot(QDir::cleanPath(QDir::fromNativeSeparators(folder)));
    if (root.isEmpty() || !file.isAbsolute() || file.suffix().compare("mp4", Qt::CaseInsensitive))
        return false;
    // Check the live path again before preview, application or removal.
    const QFileInfo current(file.filePath());
    if (!contained(root, current) || !current.isFile() || !current.isReadable())
        return false;
    auto parent = current.absolutePath();
    while (parent.compare(root, videoPathCase) != 0) {
        const QFileInfo directory(parent);
        if (directory.isSymLink() || directory.isJunction() || directory.isHidden()
            || directory.fileName().startsWith(".workshop-", Qt::CaseInsensitive))
            return false;
        const auto next = directory.absolutePath();
        if (next.size() >= parent.size())
            return false;
        parent = next;
    }
    return !current.isHidden();
}

Library readLibrary(const QString &folder, const std::atomic_bool &cancelled) {
    Library result;
    if (cancelled.load())
        return result;
    const auto root = prepareVideoDirectory(folder);
    if (root.isEmpty()) {
        result.status = "视频目录不存在、无法读取或不支持，请重新选择目录。";
        return result;
    }

    // Enumerate one level at a time so junctions and staging trees can be
    // rejected before descent. Breadth first also prioritizes shallow watches.
    QQueue<QString> pending;
    pending.enqueue(root);
    int queued = 1;
    int visited = 0;
    QList<VideoEntry> videos;
    bool unreadable = false;
    bool truncated = false;
    bool stop = false;
    qint64 bytes = 0;
    bool sizeOverflow = false;
    while (!pending.isEmpty() && !stop) {
        if (cancelled.load())
            return {};
        const auto directory = pending.dequeue();
        const QFileInfo current(directory);
        if (directory != root) {
            if (reservedPath(directory)) continue;
            if (!contained(root, current) || !current.isDir() || !current.isReadable()) {
                unreadable = true;
                continue;
            }
        }
        if (result.directories.size() < maxWatches)
            result.directories.insert(directory, current.lastModified().toMSecsSinceEpoch());
        else
            result.watchLimit = true;

        using Flag = QDirListing::IteratorFlag;
        for (const auto &entry : QDirListing(directory, Flag::IncludeHidden | Flag::ExcludeOther)) {
            if (cancelled.load())
                return {};
            if (++visited > maxEntries) {
                stop = true;
                break;
            }
            if (entry.isHidden() || entry.isSymLink())
                continue;
            if (entry.isDir()) {
                if (entry.fileName().startsWith(".workshop-", Qt::CaseInsensitive)
                    || entry.fileInfo().isJunction())
                    continue;
                if (queued >= maxDirectories) {
                    truncated = true;
                    continue;
                }
                pending.enqueue(entry.absoluteFilePath());
                ++queued;
                continue;
            }
            if (entry.suffix().compare("mp4", Qt::CaseInsensitive) || !entry.isFile())
                continue;
            const auto file = entry.fileInfo();
            if (!contained(root, file) || !file.isReadable()) {
                unreadable = true;
                continue;
            }
            if (videos.size() >= maxVideos) {
                stop = true;
                break;
            }
            videos.append(VideoEntry{file, file.lastModified().toMSecsSinceEpoch()});
            const auto size = file.size();
            if (size < 0 || size > std::numeric_limits<qint64>::max() - bytes)
                sizeOverflow = true;
            else
                bytes += size;
        }
    }
    if (cancelled.load())
        return {};
    std::sort(videos.begin(), videos.end(), [](const VideoEntry &a, const VideoEntry &b) {
        if (a.modified == b.modified)
            return a.file.filePath() < b.file.filePath();
        return a.modified > b.modified;
    });
    result.files.reserve(videos.size());
    for (const auto &video : std::as_const(videos))
        result.files.append(video.file);
    result.status = videos.isEmpty() ? QString("未找到可读取的 MP4，请检查目录和读取权限。")
                                     : QString("%1 段").arg(videos.size());
    if (!videos.isEmpty() && !sizeOverflow)
        result.status += " · " + QLocale().formattedDataSize(bytes);
    if (truncated || stop) {
        if (queued > maxWatches)
            result.watchLimit = true;
        result.status += "  已达到扫描上限，仅显示部分结果，请选择更小的目录。";
    }
    if (unreadable)
        result.status += "  已跳过无法读取的项目。";
    return cancelled.load() ? Library{} : result;
}
} // namespace boot
