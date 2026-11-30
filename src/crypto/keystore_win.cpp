// Trousseau, Windows : la clé est chiffrée par DPAPI pour le compte Windows (lisible seulement une fois connecté
// sous ce compte) et rangée à côté de la configuration, dans p2pchat.key.
#include "keystore.h"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <dpapi.h>

namespace {

// Message de Windows, dans la langue du système
QString lastError()
{
    const DWORD code = ::GetLastError();
    wchar_t *text = nullptr;
    const DWORD n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
                                         | FORMAT_MESSAGE_IGNORE_INSERTS,
                                     nullptr, code, 0, reinterpret_cast<wchar_t *>(&text), 0, nullptr);
    QString message = n ? QString::fromWCharArray(text, int(n)).trimmed() : QString();
    if (text)
        ::LocalFree(text);
    return message.isEmpty() ? QStringLiteral("0x%1").arg(code, 8, 16, QLatin1Char('0')) : message;
}

class DpapiStore : public KeyStore
{
public:
    explicit DpapiStore(const QString &settingsFile)
        : m_path(QFileInfo(settingsFile).absolutePath() + QStringLiteral("/p2pchat.key"))
    {
    }

    Status load(QByteArray &key, QString *error) override
    {
        QFile f(m_path);
        if (!f.exists())
            return NotFound;
        if (!f.open(QIODevice::ReadOnly)) {
            if (error)
                *error = f.errorString();
            return Failed;
        }
        QByteArray blob = f.readAll();
        DATA_BLOB in{DWORD(blob.size()), reinterpret_cast<BYTE *>(blob.data())};
        DATA_BLOB out{};
        if (!::CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
            if (error)
                *error = lastError();
            return Failed; // autre compte Windows, profil restauré ailleurs…
        }
        key = QByteArray(reinterpret_cast<const char *>(out.pbData), int(out.cbData));
        ::SecureZeroMemory(out.pbData, out.cbData);
        ::LocalFree(out.pbData);
        return Ok;
    }

    Status save(const QByteArray &key, QString *error) override
    {
        QByteArray plain = key;
        DATA_BLOB in{DWORD(plain.size()), reinterpret_cast<BYTE *>(plain.data())};
        DATA_BLOB out{};
        if (!::CryptProtectData(&in, L"P2P Chat", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
            if (error)
                *error = lastError();
            return Failed;
        }
        const QByteArray blob(reinterpret_cast<const char *>(out.pbData), int(out.cbData));
        ::LocalFree(out.pbData);
        QSaveFile f(m_path);
        if (!f.open(QIODevice::WriteOnly) || f.write(blob) != blob.size() || !f.commit()) {
            if (error)
                *error = f.errorString();
            return Failed;
        }
        return Ok;
    }

private:
    QString m_path;
};

} // namespace

std::unique_ptr<KeyStore> KeyStore::system(const QString &settingsFile)
{
    return std::make_unique<DpapiStore>(settingsFile);
}
