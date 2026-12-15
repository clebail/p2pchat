#include "localname.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

#if defined(Q_OS_UNIX) && !defined(Q_OS_ANDROID)
#include <sys/un.h>
#include <unistd.h>
#endif

namespace LocalName {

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
