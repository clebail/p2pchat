#include "folderindex.h"

#include "crypto.h"
#include "syncpath.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

#include <algorithm>

namespace FolderSync {

namespace {

constexpr int Format = 1;
// Au-delà, refusé à la lecture : quelques Go de fichiers tiennent en quelques Mo d'index (44 caractères par morceau)
constexpr qint64 MaxIndexBytes = 512 * 1024 * 1024;

QByteArray aad(const QString &folderId)
{
    return QByteArrayLiteral("p2pchat-folder-index:") + folderId.toLatin1();
}

} // namespace

// ---------------------------------------------------------------- Entrée

QByteArray FileEntry::hashOf(const QList<QByteArray> &blocks)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    for (const QByteArray &b : blocks)
        h.addData(b);
    return h.result();
}

QJsonObject FileEntry::toJson(bool withBlocks) const
{
    QJsonObject o{{"p", path}, {"v", version.toJson()}, {"q", QString::number(sequence)}};
    if (deleted) {
        o.insert("d", true);
    } else {
        o.insert("s", QString::number(size));
        o.insert("m", QString::number(modifiedMs));
        o.insert("h", QString::fromLatin1(blocksHash.toBase64()));
        if (withBlocks) {
            QJsonArray b;
            for (const QByteArray &h : blocks)
                b.append(QString::fromLatin1(h.toBase64()));
            o.insert("b", b);
        }
    }
    return o;
}

std::optional<FileEntry> FileEntry::fromJson(const QJsonObject &o, QString *why)
{
    const auto refuse = [why](const QString &reason) -> std::optional<FileEntry> {
        if (why)
            *why = reason;
        return std::nullopt;
    };
    FileEntry e;
    e.path = checkPath(o.value("p").toString(), why);
    if (e.path.isEmpty() || e.path != o.value("p").toString())
        return refuse(why && !why->isEmpty() ? *why : Texts::tr("chemin pas sous sa forme canonique"));
    const auto version = Version::fromJson(o.value("v"));
    if (!version || version->isEmpty())
        return refuse(Texts::tr("version illisible"));
    e.version = *version;
    bool ok = false;
    e.sequence = o.value("q").toString().toULongLong(&ok);
    if (!ok)
        return refuse(Texts::tr("numéro illisible"));
    e.deleted = o.value("d").toBool();
    if (e.deleted)
        return e;
    e.size = o.value("s").toString().toLongLong(&ok);
    if (!ok || e.size < 0 || e.size > MaxFileBytes)
        return refuse(Texts::tr("taille illisible"));
    e.modifiedMs = o.value("m").toString().toLongLong(&ok);
    if (!ok)
        return refuse(Texts::tr("date illisible"));
    e.blocksHash = QByteArray::fromBase64(o.value("h").toString().toLatin1());
    if (e.blocksHash.size() != 32)
        return refuse(Texts::tr("empreinte de morceau illisible"));
    if (!o.contains("b"))
        return e; // l'index d'un autre poste : son empreinte seule
    const QJsonArray b = o.value("b").toArray();
    if (b.size() != blockCount(e.size))
        return refuse(Texts::tr("nombre de morceaux faux"));
    e.blocks.reserve(b.size());
    for (const QJsonValue &v : b) {
        const QByteArray h = QByteArray::fromBase64(v.toString().toLatin1());
        if (h.size() != 32)
            return refuse(Texts::tr("empreinte de morceau illisible"));
        e.blocks << h;
    }
    if (hashOf(e.blocks) != e.blocksHash)
        return refuse(Texts::tr("empreinte de morceau illisible"));
    return e;
}

// ---------------------------------------------------------------- Index

Index::Index(const QString &folderId, const QString &device, const QString &epoch)
    : m_folderId(folderId), m_device(device),
      m_epoch(epoch.isEmpty() ? QString::fromLatin1(Crypto::randomBytes(EpochBytes).toHex()) : epoch)
{
}

bool Index::isEpoch(const QString &epoch)
{
    if (epoch.size() != 2 * EpochBytes)
        return false;
    for (const QChar c : epoch)
        if (!((c >= QLatin1Char('0') && c <= QLatin1Char('9')) || (c >= QLatin1Char('a') && c <= QLatin1Char('f'))))
            return false;
    return true;
}

QString Index::newFolderId()
{
    return QString::fromLatin1(Crypto::randomBytes(FolderIdBytes).toHex());
}

bool Index::isFolderId(const QString &id)
{
    if (id.size() != 2 * FolderIdBytes)
        return false;
    for (const QChar c : id)
        if (!((c >= QLatin1Char('0') && c <= QLatin1Char('9')) || (c >= QLatin1Char('a') && c <= QLatin1Char('f'))))
            return false;
    return true;
}

const FileEntry *Index::entry(const QString &path) const
{
    const auto it = m_entries.constFind(path);
    return it == m_entries.cend() ? nullptr : &it.value();
}

QList<FileEntry> Index::entries() const
{
    QList<FileEntry> out = m_entries.values();
    std::sort(out.begin(), out.end(), [](const FileEntry &a, const FileEntry &b) { return a.path < b.path; });
    return out;
}

QList<FileEntry> Index::since(quint64 sequence, int max) const
{
    QList<FileEntry> out;
    for (auto it = m_bySequence.upperBound(sequence); it != m_bySequence.cend() && out.size() < max; ++it)
        out << m_entries.value(it.value());
    return out;
}

void Index::put(const FileEntry &e)
{
    const auto old = m_entries.constFind(e.path);
    if (old != m_entries.cend())
        m_bySequence.remove(old->sequence);
    m_entries.insert(e.path, e);
    m_bySequence.insert(e.sequence, e.path);
}

bool Index::recordLocal(const FileEntry &found, qint64 nowMs)
{
    FileEntry e = found;
    if (e.blocksHash.isEmpty())
        e.blocksHash = FileEntry::hashOf(e.blocks);
    const auto it = m_entries.find(e.path);
    if (it == m_entries.end() && m_entries.size() >= MaxEntries)
        return false;
    if (it != m_entries.end() && it->sameContent(e)) {
        it->modifiedMs = e.modifiedMs;
        return true;
    }
    e.version = it == m_entries.end() ? Version() : it->version;
    e.version.bump(m_device, quint64(qMax<qint64>(0, nowMs / 1000)));
    e.sequence = ++m_sequence;
    put(e);
    return true;
}

bool Index::recordDeleted(const QString &path, qint64 nowMs)
{
    const auto it = m_entries.constFind(path);
    if (it == m_entries.cend() || it->deleted)
        return false;
    FileEntry e = *it;
    e.deleted = true;
    e.size = 0;
    e.modifiedMs = 0;
    e.blocks.clear();
    e.blocksHash.clear();
    e.version.bump(m_device, quint64(qMax<qint64>(0, nowMs / 1000)));
    e.sequence = ++m_sequence;
    put(e);
    return true;
}

bool Index::recordReceived(const FileEntry &applied)
{
    if (!m_entries.contains(applied.path) && m_entries.size() >= MaxEntries)
        return false;
    FileEntry e = applied;
    if (e.deleted) {
        e.size = 0;
        e.modifiedMs = 0;
        e.blocks.clear();
        e.blocksHash.clear();
    } else if (e.blocksHash.isEmpty()) {
        e.blocksHash = FileEntry::hashOf(e.blocks);
    }
    e.sequence = ++m_sequence;
    put(e);
    return true;
}

bool Index::recordRemote(const FileEntry &announced)
{
    if (!m_entries.contains(announced.path) && m_entries.size() >= MaxEntries)
        return false;
    FileEntry e = announced;
    e.blocks.clear(); // jamais gardées pour un autre poste : elles viennent à la demande, vérifiées
    // Un numéro déjà pris par un autre chemin (index de l'autre poste incohérent) : l'ancien est oublié
    const auto taken = m_bySequence.constFind(e.sequence);
    if (taken != m_bySequence.cend() && taken.value() != e.path)
        m_entries.remove(taken.value());
    put(e);
    m_sequence = qMax(m_sequence, e.sequence);
    return true;
}

void Index::reset(const QString &epoch)
{
    m_entries.clear();
    m_bySequence.clear();
    m_sequence = 0;
    m_epoch = epoch;
}

QByteArray Index::toJson() const
{
    QJsonArray files;
    for (const FileEntry &e : entries())
        files.append(e.toJson(!e.blocks.isEmpty())); // pas de liste dans l'index d'un autre poste
    const QJsonObject root{{"format", Format},
                           {"folder", m_folderId},
                           {"device", m_device},
                           {"e", m_epoch},
                           {"q", QString::number(m_sequence)},
                           {"files", files}};
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

std::optional<Index> Index::fromJson(const QByteArray &json, QString *why)
{
    const auto refuse = [why](const QString &reason) -> std::optional<Index> {
        if (why)
            *why = reason;
        return std::nullopt;
    };
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    if (root.value("format").toInt() != Format)
        return refuse(Texts::tr("index illisible"));
    const QString folder = root.value("folder").toString(), device = root.value("device").toString();
    if (!isFolderId(folder) || device.isEmpty() || device.size() > MaxDeviceIdLength)
        return refuse(Texts::tr("index illisible"));
    const QString epoch = root.value("e").toString();
    if (!isEpoch(epoch))
        return refuse(Texts::tr("index illisible"));
    Index index(folder, device, epoch);
    bool ok = false;
    index.m_sequence = root.value("q").toString().toULongLong(&ok);
    if (!ok)
        return refuse(Texts::tr("index illisible"));
    const QJsonArray files = root.value("files").toArray();
    if (files.size() > MaxEntries)
        return refuse(Texts::tr("trop de fichiers dans l'index"));
    for (const QJsonValue &v : files) {
        auto e = FileEntry::fromJson(v.toObject(), why);
        if (!e || e->sequence == 0 || e->sequence > index.m_sequence || index.m_entries.contains(e->path) ||
            index.m_bySequence.contains(e->sequence))
            return refuse(Texts::tr("index illisible"));
        index.put(*e);
    }
    return index;
}

bool Index::save(const QString &file, const QByteArray &key) const
{
    QByteArray data = toJson();
    if (!key.isEmpty()) {
        data = Crypto::seal(key, data, aad(m_folderId));
        if (data.isEmpty())
            return false;
    }
    QDir().mkpath(QFileInfo(file).absolutePath());
    QSaveFile f(file);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    f.write(data);
    return f.commit();
}

std::optional<Index> Index::load(const QString &file, const QString &folderId, const QByteArray &key,
                                 QString *why)
{
    const auto refuse = [why](const QString &reason) -> std::optional<Index> {
        if (why)
            *why = reason;
        return std::nullopt;
    };
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly) || f.size() > MaxIndexBytes)
        return refuse(Texts::tr("index illisible"));
    const QByteArray data = f.readAll();
    // Chiffré d'abord : un index chiffré commence par des octets au hasard, « { » une fois sur 256
    QByteArray plain;
    if (key.isEmpty() || !Crypto::open(key, data, plain, aad(folderId))) {
        if (!data.startsWith('{'))
            return refuse(Texts::tr("index illisible (clé différente, ou fichier abîmé)"));
        plain = data;
    }
    auto index = fromJson(plain, why);
    if (index && index->folderId() != folderId)
        return refuse(Texts::tr("index d'un autre dossier"));
    return index;
}

} // namespace FolderSync
