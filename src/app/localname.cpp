#include "localname.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocalSocket>
#include <QStandardPaths>

#if defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID)
#include <sys/un.h>
#include <unistd.h>
#endif
#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <vector>
#endif

namespace LocalName {

#ifdef Q_OS_WIN
namespace {

// SID de l'utilisateur d'un processus ; vide : inaccessible (celui d'un autre compte, le plus souvent)
std::vector<BYTE> userOf(HANDLE process)
{
    HANDLE token = nullptr;
    if (!::OpenProcessToken(process, TOKEN_QUERY, &token))
        return {};
    DWORD size = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    const bool ok = size > 0 && ::GetTokenInformation(token, TokenUser, buffer.data(), size, &size);
    ::CloseHandle(token);
    if (!ok)
        return {};
    const PSID sid = reinterpret_cast<const TOKEN_USER *>(buffer.data())->User.Sid;
    const DWORD length = ::GetLengthSid(sid);
    std::vector<BYTE> out(length);
    if (!::CopySid(length, out.data(), sid))
        return {};
    return out;
}

} // namespace
#endif

bool serverIsOurs(const QLocalSocket &socket)
{
#ifdef Q_OS_WIN
    ULONG pid = 0;
    if (!::GetNamedPipeServerProcessId(reinterpret_cast<HANDLE>(socket.socketDescriptor()), &pid))
        return false;
    const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return false;
    const std::vector<BYTE> theirs = userOf(process);
    ::CloseHandle(process);
    const std::vector<BYTE> mine = userOf(::GetCurrentProcess());
    return !mine.empty() && theirs == mine;
#else
    Q_UNUSED(socket)
    return true;
#endif
}

QString privateDir()
{
#if defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID)
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (dir.isEmpty() || !QDir().mkpath(dir))
        return {};
    // À nous seuls : personne d'autre ne peut y créer de fichier
    const QFileInfo info(dir);
    if (info.ownerId() != ::getuid() || (info.permissions() & (QFile::WriteGroup | QFile::WriteOther)))
        return {};
    return info.canonicalFilePath();
#else
    return {};
#endif
}

QString forDataDir(const QString &prefix, const QString &dataDir)
{
    const QString name =
        prefix +
        QString::fromLatin1(
            QCryptographicHash::hash(QDir(dataDir).absolutePath().toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
#if defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID)
    const QString dir = privateDir();
    if (!dir.isEmpty()) {
        const QString path = dir + QLatin1Char('/') + name;
        // Chemin de socket Unix limité (104 octets sous macOS, 108 sous Linux, zéro final compris)
        if (QFile::encodeName(path).size() < int(sizeof(sockaddr_un::sun_path)))
            return path;
    }
    qWarning("LocalName : pas de dossier privé pour le socket %s, /tmp à défaut", qPrintable(name));
#endif
    return name;
}

} // namespace LocalName
