// Trousseau, macOS : mot de passe générique du Trousseau de la session (service « P2P Chat »)
#include "keystore.h"

#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

namespace {

QString message(OSStatus status)
{
    QString text;
    if (CFStringRef s = SecCopyErrorMessageString(status, nullptr)) {
        text = QString::fromCFString(s);
        CFRelease(s);
    }
    return text.isEmpty() ? QStringLiteral("OSStatus %1").arg(status) : text;
}

class KeychainStore : public KeyStore
{
public:
    explicit KeychainStore(const QString &settingsFile) : m_account(settingsFile) {}

    Status load(QByteArray &key, QString *error) override
    {
        CFMutableDictionaryRef query = baseQuery();
        CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
        CFDictionarySetValue(query, kSecMatchLimit, kSecMatchLimitOne);
        CFTypeRef result = nullptr;
        const OSStatus status = SecItemCopyMatching(query, &result);
        CFRelease(query);
        if (status == errSecItemNotFound)
            return NotFound;
        if (status != errSecSuccess) {
            if (error)
                *error = message(status);
            return status == errSecNotAvailable || status == errSecNoSuchKeychain ? Unavailable : Failed;
        }
        key = QByteArray::fromCFData(static_cast<CFDataRef>(result));
        CFRelease(result);
        return Ok;
    }

    Status save(const QByteArray &key, QString *error) override
    {
        CFDataRef data = key.toCFData();
        CFMutableDictionaryRef query = baseQuery();
        CFMutableDictionaryRef add = CFDictionaryCreateMutableCopy(nullptr, 0, query);
        CFDictionarySetValue(add, kSecValueData, data);
        CFDictionarySetValue(add, kSecAttrLabel, CFSTR("P2P Chat"));
        OSStatus status = SecItemAdd(add, nullptr);
        if (status == errSecDuplicateItem) {
            CFMutableDictionaryRef update = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                                      &kCFTypeDictionaryValueCallBacks);
            CFDictionarySetValue(update, kSecValueData, data);
            status = SecItemUpdate(query, update);
            CFRelease(update);
        }
        CFRelease(add);
        CFRelease(query);
        CFRelease(data);
        if (status == errSecSuccess)
            return Ok;
        if (error)
            *error = message(status);
        return status == errSecNotAvailable || status == errSecNoSuchKeychain ? Unavailable : Failed;
    }

private:
    CFMutableDictionaryRef baseQuery() const
    {
        CFMutableDictionaryRef q = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                             &kCFTypeDictionaryValueCallBacks);
        CFStringRef account = m_account.toCFString();
        CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
        CFDictionarySetValue(q, kSecAttrService, CFSTR("P2P Chat"));
        CFDictionarySetValue(q, kSecAttrAccount, account);
        CFRelease(account);
        return q;
    }

    QString m_account;
};

} // namespace

std::unique_ptr<KeyStore> KeyStore::system(const QString &settingsFile)
{
    return std::make_unique<KeychainStore>(settingsFile);
}
