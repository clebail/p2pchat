#include "library.h"

#include "breaker.h"

#include <QDir>
#include <QFile>
#include <QSaveFile>

#include <algorithm>

namespace Apps {

Library::Library(const QString &dir, QObject *parent) : QObject(parent), m_dir(dir)
{
    load();
}

QString Library::pathOf(const QString &id) const
{
    return m_dir + QLatin1Char('/') + id + QStringLiteral(".p2papp");
}

void Library::load()
{
    m_packages.clear();
    const QDir dir(m_dir);
    for (const QString &name : dir.entryList({QStringLiteral("*.p2papp")}, QDir::Files, QDir::Name)) {
        QFile f(dir.filePath(name));
        if (!f.open(QIODevice::ReadOnly) || f.size() > Package::MaxArchiveBytes)
            continue;
        const std::optional<Package> p = Package::fromArchive(f.readAll());
        // Rangé sous son identifiant : un fichier renommé ou remplacé sur le disque n'est pas repris
        if (p && name == p->id + QStringLiteral(".p2papp") && !Package::reservedIds().contains(p->id) &&
            Package::isKnownKind(p->kind))
            m_packages << *p;
    }
    std::sort(m_packages.begin(), m_packages.end(), [](const Package &a, const Package &b) {
        return QString::localeAwareCompare(a.name, b.name) < 0;
    });
}

std::optional<Package> Library::find(const QString &id) const
{
    for (const Package &p : m_packages)
        if (p.id == id)
            return p;
    return std::nullopt;
}

std::optional<Package> Library::check(const QByteArray &archive, QString *error,
                                      std::optional<Package> *replaced) const
{
    std::optional<Package> p = Package::fromArchive(archive, error);
    if (!p)
        return std::nullopt;
    if (Package::reservedIds().contains(p->id)) {
        if (error)
            *error = tr("une application intégrée à P2P Chat porte déjà cet identifiant (« %1 »)").arg(p->id);
        return std::nullopt;
    }
    if (!Package::isKnownKind(p->kind)) {
        if (error)
            *error = tr("cette version de P2P Chat ne connaît pas sa sorte (« %1 »)").arg(p->kind);
        return std::nullopt;
    }
    if (replaced)
        *replaced = find(p->id);
    return p;
}

std::optional<Package> Library::install(const QByteArray &archive, QString *error)
{
    std::optional<Package> p = check(archive, error);
    if (!p)
        return std::nullopt;
    QSaveFile f(pathOf(p->id)); // tout ou rien : jamais un paquet à moitié écrit
    if (!QDir().mkpath(m_dir) || !f.open(QIODevice::WriteOnly) || f.write(archive) != archive.size() || !f.commit()) {
        if (error)
            *error = tr("écriture impossible dans %1").arg(m_dir);
        return std::nullopt;
    }
    Breaker::enable(p->fingerprint); // installé à nouveau, en connaissance de cause (cf. breaker.h)
    load();
    emit changed();
    return p;
}

bool Library::uninstall(const QString &id)
{
    if (!find(id) || !QFile::remove(pathOf(id)))
        return false;
    load();
    emit changed();
    return true;
}

QByteArray Library::archive(const QString &id) const
{
    if (!find(id))
        return {};
    QFile f(pathOf(id));
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

} // namespace Apps
