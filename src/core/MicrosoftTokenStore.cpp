#include "MicrosoftTokenStore.h"

#ifdef Q_OS_WIN
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <qt_windows.h>
#include <dpapi.h>
#elif defined(Q_OS_MACOS)
#include <Security/Security.h>
#endif

namespace MyChatty::MicrosoftTokenStore {

#ifdef Q_OS_WIN
static QString path(const QByteArray &account)
{
    const QString file = account.startsWith("MyChatty/Microsoft365/")
        ? QStringLiteral("microsoft365.bin")
        : QStringLiteral("connector-") + QString::fromLatin1(QCryptographicHash::hash(account, QCryptographicHash::Sha256).toHex()) + ".bin";
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/" + file;
}

// Bind the blob to both the Windows user and the configured tenant/application.
static QByteArray protect(const QByteArray &input, const QByteArray &account, bool encrypt)
{
    auto blob = [](const QByteArray &bytes) -> DATA_BLOB {
        return {DWORD(bytes.size()), reinterpret_cast<BYTE *>(const_cast<char *>(bytes.constData()))};
    };
    auto data = blob(input);
    auto entropy = blob(account);
    DATA_BLOB output{};
    const auto ok = encrypt
        ? CryptProtectData(&data, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output)
        : CryptUnprotectData(&data, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output);
    if (!ok)
        return {};
    QByteArray result(reinterpret_cast<char *>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
}

QByteArray read(const QByteArray &account)
{
    QFile file(path(account));
    if (!file.open(QIODevice::ReadOnly) || file.size() > 8 * 1024 * 1024)
        return {};
    return protect(file.readAll(), account, false);
}

bool write(const QByteArray &account, const QByteArray &token)
{
    const auto encrypted = protect(token, account, true);
    QSaveFile file(path(account));
    return !encrypted.isEmpty() && QDir().mkpath(QFileInfo(path(account)).absolutePath())
        && file.open(QIODevice::WriteOnly) && file.write(encrypted) == encrypted.size() && file.commit();
}

bool remove(const QByteArray &account)
{
    return !QFile::exists(path(account)) || QFile::remove(path(account));
}

#elif defined(Q_OS_MACOS)
static CFMutableDictionaryRef key(const QByteArray &account)
{
    auto query = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks);
    auto name = CFStringCreateWithCString(nullptr, account.constData(), kCFStringEncodingUTF8);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, CFSTR("de.ndurner.MyChatty.microsoft365"));
    CFDictionarySetValue(query, kSecAttrAccount, name);
    CFRelease(name);
    return query;
}

QByteArray read(const QByteArray &account)
{
    auto query = key(account);
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
    CFTypeRef value = nullptr;
    QByteArray token;
    if (SecItemCopyMatching(query, &value) == errSecSuccess) {
        auto data = static_cast<CFDataRef>(value);
        token = QByteArray(reinterpret_cast<const char *>(CFDataGetBytePtr(data)), CFDataGetLength(data));
        CFRelease(data);
    }
    CFRelease(query);
    return token;
}

bool write(const QByteArray &account, const QByteArray &token)
{
    auto query = key(account);
    auto data = CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(token.constData()), token.size());
    auto update = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                            &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(update, kSecValueData, data);
    auto status = SecItemUpdate(query, update);
    if (status == errSecItemNotFound) {
        CFDictionarySetValue(query, kSecValueData, data);
        status = SecItemAdd(query, nullptr);
    }
    CFRelease(update);
    CFRelease(data);
    CFRelease(query);
    return status == errSecSuccess;
}

bool remove(const QByteArray &account)
{
    auto query = key(account);
    auto status = SecItemDelete(query);
    CFRelease(query);
    return status == errSecSuccess || status == errSecItemNotFound;
}
#endif
} // namespace MyChatty::MicrosoftTokenStore
