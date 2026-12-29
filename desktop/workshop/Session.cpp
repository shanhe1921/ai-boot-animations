// SPDX-License-Identifier: GPL-3.0-only
#include "Session.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QScopeGuard>
#include <utility>

#ifdef Q_OS_MACOS
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#elif defined(Q_OS_WIN)
#include <qt_windows.h>
#include <wincrypt.h>
#endif

namespace boot::workshop {
namespace {
constexpr qsizetype maxConfig = 1024 * 1024;

#ifdef Q_OS_MACOS
CFMutableDictionaryRef keychainQuery() {
    auto query = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                            &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService,
                         CFSTR("io.github.wynneceles.codex-antigravity-boot-animation.SteamWorkshop"));
    CFDictionarySetValue(query, kSecAttrAccount, CFSTR("Steam Workshop"));
    return query;
}
#elif defined(Q_OS_WIN)
QString sessionPath(const QString &dataDir) {
    return QDir(dataDir).filePath("SteamWorkshop.dpapi");
}

bool protect(QByteArray &data, bool encrypt) {
    DATA_BLOB source{static_cast<DWORD>(data.size()), reinterpret_cast<BYTE *>(data.data())};
    DATA_BLOB output{};
    const BOOL ok = encrypt
        ? CryptProtectData(&source, L"Steam Workshop", nullptr, nullptr, nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN, &output)
        : CryptUnprotectData(&source, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    if (!ok)
        return false;
    data.fill(0);
    data = QByteArray(reinterpret_cast<const char *>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return true;
}
#endif
}

bool validAccount(const QString &value) {
    if (value.isEmpty() || value.startsWith('-') || value.size() > 256)
        return false;
    for (QChar ch : value) {
        if (!ch.isPrint() || ch.isSpace())
            return false;
    }
    return true;
}

bool Session::valid() const {
    return validAccount(account) && !configuration.isEmpty() && configuration.size() <= maxConfig
        && !configuration.contains('\n') && !configuration.contains('\r')
        && !QByteArray::fromBase64(configuration, QByteArray::AbortOnBase64DecodingErrors).isEmpty();
}

bool loadSession(const QString &dataDir, Session &session) {
    session = {};
    QByteArray bytes;
#ifdef Q_OS_MACOS
    Q_UNUSED(dataDir)
    auto query = keychainQuery();
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
    CFTypeRef item = nullptr;
    const auto status = SecItemCopyMatching(query, &item);
    CFRelease(query);
    if (status == errSecItemNotFound)
        return true;
    if (status != errSecSuccess || !item)
        return false;
    const auto release = qScopeGuard([item] { CFRelease(item); });
    if (CFGetTypeID(item) != CFDataGetTypeID())
        return false;
    const auto raw = static_cast<CFDataRef>(item);
    if (CFDataGetLength(raw) > maxConfig * 2)
        return false;
    bytes = QByteArray(reinterpret_cast<const char *>(CFDataGetBytePtr(raw)), CFDataGetLength(raw));
#elif defined(Q_OS_WIN)
    QFile file(sessionPath(dataDir));
    if (!file.exists())
        return true;
    if (QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly) || file.size() > maxConfig * 2)
        return false;
    bytes = file.read(maxConfig * 2);
    if (!protect(bytes, false))
        return false;
#endif
    const auto object = QJsonDocument::fromJson(bytes).object();
    Session data{object.value("account").toString(), object.value("configuration").toString().toLatin1()};
    if (!data.valid())
        return false;
    session = std::move(data);
    return true;
}

bool saveSession(const QString &dataDir, const Session &session) {
    if (!session.valid())
        return false;
    QJsonObject object{{"account", session.account}, {"configuration", QString::fromLatin1(session.configuration)}};
    auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
#ifdef Q_OS_MACOS
    Q_UNUSED(dataDir)
    auto query = keychainQuery();
    auto value = CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(bytes.constData()), bytes.size());
    auto change = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                             &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(change, kSecValueData, value);
    auto status = SecItemUpdate(query, change);
    if (status == errSecItemNotFound) {
        CFDictionarySetValue(query, kSecValueData, value);
        status = SecItemAdd(query, nullptr);
    }
    CFRelease(change);
    CFRelease(value);
    CFRelease(query);
    return status == errSecSuccess;
#elif defined(Q_OS_WIN)
    if (!protect(bytes, true) || !QDir().mkpath(dataDir) || QFileInfo(sessionPath(dataDir)).isSymLink())
        return false;
    QSaveFile file(sessionPath(dataDir));
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
#endif
}

bool clearSession(const QString &dataDir) {
#ifdef Q_OS_MACOS
    Q_UNUSED(dataDir)
    auto query = keychainQuery();
    const auto result = SecItemDelete(query);
    CFRelease(query);
    return result == errSecSuccess || result == errSecItemNotFound;
#elif defined(Q_OS_WIN)
    QFile file(sessionPath(dataDir));
    return !file.exists() || file.remove();
#endif
}
}
