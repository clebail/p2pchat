#include "filestore.h"

#include "crypto.h"
#include "protocol.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QMimeDatabase>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStorageInfo>
#include <QTemporaryFile>
#include <QtEndian>

#if defined(Q_OS_WIN)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#elif defined(Q_OS_MACOS)
#  include <sys/xattr.h>
#endif
#ifdef Q_OS_UNIX
#  include <unistd.h>
#endif

namespace Files {

namespace {

constexpr auto OwnerRW = QFile::ReadOwner | QFile::WriteOwner;

QByteArray sha256(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}

QString tr(const char *text)
{
    return QCoreApplication::translate("Files", text);
}

bool enoughSpace(const QString &dir, qint64 bytes)
{
    const QStorageInfo storage(dir);
    return !storage.isValid() || storage.bytesAvailable() < 0
           || storage.bytesAvailable() >= bytes + FreeSpaceMarginBytes;
}

QString bitsToString(const QBitArray &bits)
{
    QString s(bits.size(), QLatin1Char('0'));
    for (int i = 0; i < bits.size(); ++i)
        if (bits.testBit(i))
            s[i] = QLatin1Char('1');
    return s;
}

QBitArray bitsFromString(const QString &s, int count)
{
    QBitArray bits(count);
    for (int i = 0; i < count && i < s.size(); ++i)
        bits.setBit(i, s.at(i) == QLatin1Char('1'));
    return bits;
}

} // namespace

// ---------------------------------------------------------------- Noms

QString sanitizeName(const QString &name)
{
    // Dernier élément d'un chemin, quel que soit le séparateur
    QString n = name;
    n.replace(QLatin1Char('\\'), QLatin1Char('/'));
    n = n.section(QLatin1Char('/'), -1);
    // Caractères de contrôle et interdits sous Windows, et forçage du sens d'écriture (« photo<RLO>gpj.exe »
    // s'afficherait « photoexe.jpg »)
    static const QRegularExpression forbidden(QStringLiteral("[\\x00-\\x1f\\x7f-\\x9f<>:\"/\\\\|?*\\x{2028}-\\x{202e}\\x{2066}-\\x{2069}]"));
    n.replace(forbidden, QStringLiteral("_"));
    // Ni point ni espace en tête (fichier caché, « .. ») ou en fin (refusés par Windows)
    while (!n.isEmpty() && (n.front() == QLatin1Char('.') || n.front().isSpace()))
        n.remove(0, 1);
    while (!n.isEmpty() && (n.back() == QLatin1Char('.') || n.back().isSpace()))
        n.chop(1);
    // Noms réservés sous Windows (CON, NUL, COM1…), avec ou sans extension
    static const QRegularExpression reserved(QStringLiteral("^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\\..*)?$"),
                                             QRegularExpression::CaseInsensitiveOption);
    if (reserved.match(n).hasMatch())
        n.prepend(QLatin1Char('_'));
    // Longueur raisonnable, extension gardée
    constexpr int MaxLength = 120;
    if (n.size() > MaxLength) {
        const QString ext = QFileInfo(n).suffix().left(16);
        n = n.left(MaxLength - ext.size() - 1).trimmed() + (ext.isEmpty() ? QString() : QLatin1Char('.') + ext);
    }
    return n.isEmpty() ? QStringLiteral("fichier") : n;
}

bool isRisky(const QString &name)
{
    // Liste des types sûrs plutôt que des dangereux : les seconds sont trop nombreux (.url, .iso, .chm, .terminal,
    // .webloc, macros Office…). Ni HTML ni SVG (scripts), ni documents Office à macros.
    static const QStringList safe{
        "jpg", "jpeg", "png", "gif", "webp", "bmp", "heic", "heif", "avif", "tif", "tiff",       // images
        "pdf", "txt", "md", "csv", "log", "json", "odt", "ods", "odp", "docx", "xlsx", "pptx",  // documents
        "mp3", "m4a", "aac", "ogg", "oga", "opus", "flac", "wav",                                // son
        "mp4", "m4v", "mov", "mkv", "webm", "avi",                                               // vidéo
        "zip", "7z", "tar", "gz", "tgz", "bz2", "xz"};                                           // archives
    return !safe.contains(QFileInfo(name).suffix().toLower());
}

QString formatSize(qint64 bytes)
{
    const QLocale locale; // langue de l'interface (cf. Language::apply)
    if (bytes < 1024)
        return tr("%1 octets").arg(bytes);
    if (bytes < 1024 * 1024)
        return tr("%1 Ko").arg(locale.toString(double(bytes) / 1024, 'f', bytes < 10 * 1024 ? 1 : 0));
    return tr("%1 Mo").arg(locale.toString(double(bytes) / (1024 * 1024), 'f', bytes < 10LL * 1024 * 1024 ? 1 : 0));
}

// ---------------------------------------------------------------- Fiche

int FileInfo::expectedChunks(qint64 size)
{
    return size <= 0 ? 0 : int((size + ChunkBytes - 1) / ChunkBytes);
}

qint64 FileInfo::chunkSize(int index) const
{
    if (index < 0 || index >= chunkCount())
        return 0;
    return index == chunkCount() - 1 ? size - qint64(index) * ChunkBytes : ChunkBytes;
}

QJsonObject FileInfo::toJson() const
{
    QJsonArray chunks;
    for (const QByteArray &h : chunkHashes)
        chunks.append(Protocol::toB64(h));
    return {{"n", name}, {"z", double(size)}, {"m", mime}, {"h", Protocol::toB64(sha256)}, {"c", chunks}};
}

std::optional<FileInfo> FileInfo::fromJson(const QJsonObject &o)
{
    FileInfo f;
    f.name = sanitizeName(o.value("n").toString());
    const double z = o.value("z").toDouble(-1);
    if (z < 1 || z > double(MaxFileBytes) || z != double(qint64(z)))
        return std::nullopt;
    f.size = qint64(z);
    static const QRegularExpression mimeRe(QStringLiteral("^[a-zA-Z0-9.+-]{1,60}/[a-zA-Z0-9.+-]{1,60}\\z"));
    f.mime = o.value("m").toString();
    if (!mimeRe.match(f.mime).hasMatch())
        f.mime = QStringLiteral("application/octet-stream");
    f.sha256 = Protocol::fromB64(o.value("h"));
    if (f.sha256.size() != 32)
        return std::nullopt;
    const QJsonArray chunks = o.value("c").toArray();
    if (chunks.size() != expectedChunks(f.size))
        return std::nullopt;
    for (const QJsonValue &v : chunks) {
        const QByteArray h = Protocol::fromB64(v);
        if (h.size() != 32)
            return std::nullopt;
        f.chunkHashes.append(h);
    }
    return f;
}

// ---------------------------------------------------------------- Magasin

namespace {

constexpr int SealOverhead = 12 + 16; // nonce + tag de Crypto::seal

bool isLegacyName(const QString &name)
{
    return Protocol::isHexDigest(name);
}

bool isSealedName(const QString &name)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{32}\\z"));
    return re.match(name).hasMatch();
}

// Données associées d'un morceau chiffré : il ne vaut que pour ce fichier et cette place
QByteArray chunkContext(const QByteArray &sha256, int index)
{
    char be[4];
    qToBigEndian<quint32>(quint32(index), be);
    return sha256 + QByteArray(be, 4);
}

// Fichier temporaire du magasin (import, chiffrement d'un ancien fichier) : effacé s'il traîne
bool isTemporaryName(const QString &name)
{
    return name.startsWith(QLatin1String("import-")) || name.startsWith(QLatin1String("seal-"));
}

} // namespace

FileStore::FileStore(const QString &dir, const QByteArray &key)
    : m_dir(QDir(dir).absolutePath()), m_key(key), m_nameKey(Crypto::deriveKey(key, "file-names"))
{
    QDir().mkpath(m_dir);
    QFile::setPermissions(m_dir, OwnerRW | QFile::ExeOwner);
}

bool FileStore::validId(const QString &id)
{
    // Empreinte en hexadécimal : jamais de « / » ni de « .. » dans un chemin construit à partir d'elle
    return Protocol::isHexDigest(id);
}

QString FileStore::diskName(const QString &id) const
{
    if (!sealed())
        return id;
    // Pas l'empreinte du contenu : sans la clé, on ne peut pas vérifier si un fichier connu est là
    return QString::fromLatin1(Crypto::deriveKey(m_nameKey, QByteArray::fromHex(id.toLatin1()), 16).toHex());
}

FileStore::Layout FileStore::layout(const QString &id) const
{
    Layout l;
    const QString base = m_dir + '/' + diskName(id);
    l.sealed = sealed();
    if (sealed() && !QFile::exists(base + ".json") && QFile::exists(m_dir + '/' + id + ".json")) {
        l.sealed = false; // ancien fichier, en clair (cf. legacyFiles)
        l.base = m_dir + '/' + id;
    } else {
        l.base = base;
    }
    return l;
}

qint64 FileStore::chunkOffset(const Layout &l, int index)
{
    return qint64(index) * (ChunkBytes + (l.sealed ? SealOverhead : 0));
}

qint64 FileStore::storedSize(const Layout &l, const FileInfo &info)
{
    return info.size + (l.sealed ? qint64(info.chunkCount()) * SealOverhead : 0);
}

bool FileStore::has(const QString &id) const
{
    return validId(id) && QFileInfo(layout(id).file()).isFile();
}

QStringList FileStore::complete() const
{
    QStringList ids;
    const QStringList names = QDir(m_dir).entryList(QDir::Files);
    for (const QString &name : names) {
        if (isLegacyName(name)) {
            ids << name;
        } else if (sealed() && name.endsWith(QLatin1String(".json")) && isSealedName(name.chopped(5))
                   && names.contains(name.chopped(5))) {
            // Le nom ne dit pas l'empreinte : elle est dans la fiche
            if (const auto info = readMeta(m_dir + '/' + name, true))
                ids << info->first.id();
        }
    }
    return ids;
}

bool FileStore::saveMeta(const Layout &l, const FileInfo &info, const QBitArray &received) const
{
    QSaveFile f(l.meta());
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.setPermissions(OwnerRW);
    const QByteArray json =
        QJsonDocument(QJsonObject{{"info", info.toJson()}, {"have", bitsToString(received)}}).toJson(QJsonDocument::Compact);
    const QByteArray data = l.sealed ? Crypto::seal(m_key, json, "meta") : json;
    if (data.isEmpty())
        return false;
    f.write(data);
    return f.commit();
}

std::optional<std::pair<FileInfo, QBitArray>> FileStore::readMeta(const QString &path, bool sealedMeta) const
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return std::nullopt;
    QByteArray json = f.readAll();
    if (sealedMeta) {
        QByteArray plain;
        if (!Crypto::open(m_key, json, plain, "meta"))
            return std::nullopt;
        json = plain;
    }
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    const auto parsed = FileInfo::fromJson(o.value("info").toObject());
    if (!parsed)
        return std::nullopt;
    return std::make_pair(*parsed, bitsFromString(o.value("have").toString(), parsed->chunkCount()));
}

bool FileStore::loadMeta(const QString &id, FileInfo *info, QBitArray *received) const
{
    if (!validId(id))
        return false;
    const Layout l = layout(id);
    const auto meta = readMeta(l.meta(), l.sealed);
    if (!meta || meta->first.id() != id)
        return false;
    if (info)
        *info = meta->first;
    if (received)
        *received = meta->second;
    return true;
}

std::optional<FileInfo> FileStore::info(const QString &id) const
{
    FileInfo f;
    return loadMeta(id, &f, nullptr) ? std::optional<FileInfo>(f) : std::nullopt;
}

QBitArray FileStore::received(const QString &id) const
{
    FileInfo f;
    QBitArray bits;
    if (!loadMeta(id, &f, &bits))
        return {};
    if (has(id))
        bits.fill(true);
    return bits;
}

bool FileStore::writeStoredChunk(QFile &file, const Layout &l, const FileInfo &info, int index,
                                 const QByteArray &data) const
{
    const QByteArray stored = l.sealed ? Crypto::seal(m_key, data, chunkContext(info.sha256, index)) : data;
    return !stored.isEmpty() && file.seek(chunkOffset(l, index)) && file.write(stored) == stored.size();
}

QByteArray FileStore::readStoredChunk(QFile &file, const Layout &l, const FileInfo &info, int index) const
{
    const qint64 size = info.chunkSize(index);
    if (size <= 0 || !file.seek(chunkOffset(l, index)))
        return {};
    const QByteArray stored = file.read(size + (l.sealed ? SealOverhead : 0));
    if (!l.sealed)
        return stored.size() == size ? stored : QByteArray();
    QByteArray plain;
    if (!Crypto::open(m_key, stored, plain, chunkContext(info.sha256, index)) || plain.size() != size)
        return {};
    return plain;
}

std::optional<FileInfo> FileStore::import(const QString &path, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return std::nullopt;
    };
    const QFileInfo source(path);
    if (!source.isFile())
        return fail(tr("fichier introuvable"));
    if (source.size() <= 0)
        return fail(tr("fichier vide"));
    if (source.size() > MaxFileBytes)
        return fail(tr("fichier trop volumineux (%1 Mo au plus)").arg(MaxFileBytes / (1024 * 1024)));
    if (!enoughSpace(m_dir, source.size()))
        return fail(tr("plus assez de place sur le disque"));
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly))
        return fail(tr("fichier illisible : %1").arg(in.errorString()));

    // Première lecture : les empreintes (le chiffrement des morceaux en dépend)
    FileInfo f;
    f.name = sanitizeName(source.fileName());
    f.mime = QMimeDatabase().mimeTypeForFile(source).name();
    QCryptographicHash whole(QCryptographicHash::Sha256);
    qint64 total = 0;
    while (!in.atEnd()) {
        const QByteArray chunk = in.read(ChunkBytes);
        if (chunk.isEmpty())
            return fail(tr("lecture interrompue : %1").arg(in.errorString()));
        whole.addData(chunk);
        f.chunkHashes.append(sha256(chunk));
        total += chunk.size();
        if (total > MaxFileBytes)
            return fail(tr("fichier trop volumineux (%1 Mo au plus)").arg(MaxFileBytes / (1024 * 1024)));
    }
    f.size = total;
    f.sha256 = whole.result();
    if (total <= 0)
        return fail(tr("fichier vide"));

    const QString id = f.id();
    const Layout l = layout(id);
    if (has(id)) { // déjà connu : on le garde 30 jours de plus
        QFile existing(l.file());
        if (existing.open(QIODevice::ReadWrite))
            existing.setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
        saveMeta(l, f, QBitArray(f.chunkCount(), true));
        return f;
    }

    // Seconde lecture : copie dans le magasin, morceau par morceau (chiffrés si le coffre est ouvert), en
    // vérifiant que le fichier n'a pas changé entre-temps
    QTemporaryFile out(m_dir + "/import-XXXXXX");
    out.setAutoRemove(true);
    if (!out.open())
        return fail(tr("copie impossible : %1").arg(out.errorString()));
    if (!in.seek(0))
        return fail(tr("fichier illisible : %1").arg(in.errorString()));
    for (int i = 0; i < f.chunkCount(); ++i) {
        const QByteArray chunk = in.read(f.chunkSize(i));
        if (chunk.size() != f.chunkSize(i) || sha256(chunk) != f.chunkHashes.at(i))
            return fail(tr("le fichier a changé pendant la copie"));
        if (!writeStoredChunk(out, l, f, i, chunk))
            return fail(tr("copie impossible : %1").arg(out.errorString()));
    }
    out.close();

    QFile::remove(l.part()); // téléchargement en cours du même contenu : inutile désormais
    if (!out.rename(l.file()))
        return fail(tr("copie impossible : %1").arg(out.errorString()));
    out.setAutoRemove(false);
    QFile::setPermissions(l.file(), OwnerRW);
    saveMeta(l, f, QBitArray(f.chunkCount(), true));
    return f;
}

bool FileStore::begin(const FileInfo &info, QString *error)
{
    const QString id = info.id();
    const Layout l = layout(id);
    if (has(id) || (QFile::exists(l.part()) && loadMeta(id, nullptr, nullptr)))
        return true; // déjà là, ou reprise d'un téléchargement interrompu
    if (info.size <= 0 || info.size > MaxFileBytes || info.chunkCount() != FileInfo::expectedChunks(info.size)) {
        if (error)
            *error = tr("fiche de fichier invalide");
        return false;
    }
    if (!enoughSpace(m_dir, storedSize(l, info))) {
        if (error)
            *error = tr("plus assez de place sur le disque");
        return false;
    }
    // Rien de réservé d'avance : chaque morceau, vérifié, est écrit à sa place en arrivant. Sinon, des annonces de
    // fichiers jamais envoyés (téléchargés sans demander s'ils sont petits) rempliraient le disque pour rien.
    QFile part(l.part());
    if (!part.open(QIODevice::WriteOnly)) {
        if (error)
            *error = tr("création impossible : %1").arg(part.errorString());
        return false;
    }
    part.setPermissions(OwnerRW);
    part.close();
    return saveMeta(l, info, QBitArray(info.chunkCount()));
}

bool FileStore::changeSheet(const FileInfo &info)
{
    const QString id = info.id();
    FileInfo old;
    QBitArray had;
    if (has(id) || !loadMeta(id, &old, &had) || info.chunkCount() != FileInfo::expectedChunks(info.size))
        return false;
    QBitArray have(info.chunkCount());
    for (int i = 0; i < have.size() && i < had.size(); ++i)
        have.setBit(i, had.testBit(i) && old.chunkSize(i) == info.chunkSize(i)
                           && old.chunkHashes.at(i) == info.chunkHashes.at(i));
    return saveMeta(layout(id), info, have);
}

FileStore::ChunkResult FileStore::writeChunk(const QString &id, int index, const QByteArray &data)
{
    FileInfo f;
    QBitArray have;
    if (!loadMeta(id, &f, &have))
        return ChunkResult::Unknown;
    if (has(id))
        return ChunkResult::Duplicate;
    if (index < 0 || index >= f.chunkCount())
        return ChunkResult::Rejected;
    if (have.testBit(index))
        return ChunkResult::Duplicate;
    // Le morceau doit être exactement celui que l'auteur a annoncé
    if (data.size() != f.chunkSize(index) || sha256(data) != f.chunkHashes.at(index))
        return ChunkResult::Rejected;

    const Layout l = layout(id);
    QFile part(l.part());
    if (!part.open(QIODevice::ReadWrite) || !writeStoredChunk(part, l, f, index, data))
        return ChunkResult::Rejected;
    have.setBit(index);
    if (have.count(true) < f.chunkCount()) {
        part.close();
        saveMeta(l, f, have);
        return ChunkResult::Accepted;
    }

    // Dernier morceau : le fichier entier doit avoir l'empreinte annoncée (fiche incohérente sinon)
    QCryptographicHash whole(QCryptographicHash::Sha256);
    for (int i = 0; i < f.chunkCount(); ++i) {
        const QByteArray chunk = readStoredChunk(part, l, f, i);
        if (chunk.isEmpty()) {
            part.close();
            remove(id);
            return ChunkResult::Rejected;
        }
        whole.addData(chunk);
    }
    part.resize(storedSize(l, f)); // une fiche abandonnée (cf. changeSheet) a pu l'allonger
    part.close();
    if (whole.result() != f.sha256) {
        remove(id);
        return ChunkResult::FalseSheet;
    }
    if (!part.rename(l.file()))
        return ChunkResult::Rejected;
    saveMeta(l, f, have);
    return ChunkResult::Completed;
}

QByteArray FileStore::readChunk(const QString &id, int index) const
{
    FileInfo f;
    QBitArray have;
    if (!loadMeta(id, &f, &have) || index < 0 || index >= f.chunkCount())
        return {};
    const Layout l = layout(id);
    const bool complete = QFileInfo(l.file()).isFile();
    if (!complete && !have.testBit(index))
        return {};
    QFile file(complete ? l.file() : l.part());
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return readStoredChunk(file, l, f, index);
}

bool FileStore::exportTo(const QString &id, const QString &destination, QString *error) const
{
    FileInfo f;
    if (!has(id) || !loadMeta(id, &f, nullptr)) {
        if (error)
            *error = tr("fichier introuvable");
        return false;
    }
    const Layout l = layout(id);
    QFile in(l.file());
    QSaveFile out(destination);
    if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly)) {
        if (error)
            *error = in.isOpen() ? out.errorString() : in.errorString();
        return false;
    }
    for (int i = 0; i < f.chunkCount(); ++i) {
        const QByteArray chunk = readStoredChunk(in, l, f, i);
        if (chunk.isEmpty() || out.write(chunk) != chunk.size()) {
            if (error)
                *error = chunk.isEmpty() ? tr("fichier abîmé") : out.errorString();
            out.cancelWriting();
            return false;
        }
    }
    if (out.commit())
        return true;
    if (error)
        *error = out.errorString();
    return false;
}

QStringList FileStore::legacyFiles() const
{
    QStringList ids;
    if (!sealed())
        return ids;
    for (const QString &name : QDir(m_dir).entryList(QDir::Files))
        if (isLegacyName(name) && QFile::exists(m_dir + '/' + name + ".json"))
            ids << name;
    return ids;
}

FileStore::SealJob FileStore::sealJob(const QString &id) const
{
    SealJob job;
    const Layout l = layout(id);
    const auto meta = readMeta(l.meta(), false);
    if (!sealed() || l.sealed || !meta || meta->first.id() != id)
        return job;
    job.id = id;
    job.info = meta->first;
    job.source = l.file();
    job.dir = m_dir;
    job.key = m_key;
    return job;
}

QString FileStore::runSealJob(const SealJob &job)
{
    // Sans accès au magasin lui-même : appelé hors du fil principal
    QFile in(job.source);
    QTemporaryFile out(job.dir + "/seal-XXXXXX");
    if (job.id.isEmpty() || !in.open(QIODevice::ReadOnly) || !out.open())
        return {};
    const Layout sealedLayout{true, QString()};
    for (int i = 0; i < job.info.chunkCount(); ++i) {
        const QByteArray chunk = in.read(job.info.chunkSize(i));
        if (chunk.size() != job.info.chunkSize(i) || sha256(chunk) != job.info.chunkHashes.at(i))
            return {}; // ancien fichier abîmé : laissé tel quel (il expirera)
        const QByteArray stored = Crypto::seal(job.key, chunk, chunkContext(job.info.sha256, i));
        if (stored.isEmpty() || !out.seek(chunkOffset(sealedLayout, i)) || out.write(stored) != stored.size())
            return {};
    }
    out.setAutoRemove(false);
    return out.fileName();
}

bool FileStore::commitSealJob(const SealJob &job, const QString &sealedPath)
{
    const Layout legacy = layout(job.id);
    if (sealedPath.isEmpty() || legacy.sealed || !QFileInfo(legacy.file()).isFile()) {
        QFile::remove(sealedPath); // effacé entre-temps (conversation vidée, fichier expiré…)
        return false;
    }
    Layout target{true, m_dir + '/' + diskName(job.id)};
    // Même date que l'ancien : la durée de conservation ne repart pas de zéro
    const QDateTime modified = QFileInfo(legacy.file()).lastModified();
    if (!saveMeta(target, job.info, QBitArray(job.info.chunkCount(), true)) || !QFile::rename(sealedPath, target.file())) {
        QFile::remove(sealedPath);
        QFile::remove(target.meta());
        return false;
    }
    QFile::setPermissions(target.file(), OwnerRW);
    for (const QString &path : {target.file(), target.meta()}) {
        QFile f(path);
        if (f.open(QIODevice::ReadWrite))
            f.setFileTime(modified, QFileDevice::FileModificationTime);
    }
    QFile::remove(legacy.file());
    QFile::remove(legacy.meta());
    QFile::remove(legacy.part());
    return true;
}

void FileStore::remove(const QString &id)
{
    if (!validId(id))
        return;
    for (const QString &base : {m_dir + '/' + id, m_dir + '/' + diskName(id)})
        for (const char *suffix : {"", ".part", ".json"})
            QFile::remove(base + QLatin1String(suffix));
}

int FileStore::cleanup(qint64 nowMs, qint64 maxAgeMs)
{
    // Tous les fichiers connus (complets, en cours, ou fiche seule), par nom sur le disque
    QHash<QString, qint64> lastChange;
    const QFileInfoList entries = QDir(m_dir).entryInfoList(QDir::Files);
    for (const QFileInfo &e : entries) {
        const QString base = e.fileName().section(QLatin1Char('.'), 0, 0);
        if (isTemporaryName(e.fileName())) { // copie interrompue (programme arrêté) : plus d'un jour
            if (nowMs - e.lastModified().toMSecsSinceEpoch() > 24LL * 3600 * 1000)
                QFile::remove(e.absoluteFilePath());
            continue;
        }
        if (!isLegacyName(base) && !isSealedName(base))
            continue;
        lastChange[base] = qMax(lastChange.value(base), e.lastModified().toMSecsSinceEpoch());
    }
    int removed = 0;
    for (auto it = lastChange.cbegin(); it != lastChange.cend(); ++it)
        if (nowMs - it.value() > maxAgeMs) {
            for (const char *suffix : {"", ".part", ".json"})
                QFile::remove(m_dir + '/' + it.key() + QLatin1String(suffix));
            ++removed;
        }
    return removed;
}

void FileStore::clear()
{
    const QFileInfoList entries = QDir(m_dir).entryInfoList(QDir::Files);
    for (const QFileInfo &e : entries) {
        const QString name = e.fileName();
        const QString base = name.section(QLatin1Char('.'), 0, 0);
        if (isLegacyName(base) || isSealedName(base) || isTemporaryName(name))
            QFile::remove(e.absoluteFilePath());
    }
}

// ---------------------------------------------------------------- Dossiers et marques

bool makePrivateDir(const QString &path)
{
    QDir().mkpath(path);
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    const QFileInfo info(path);
    if (!info.isDir() || info.isSymLink())
        return false;
#ifdef Q_OS_UNIX
    constexpr auto Others = QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther
                            | QFile::WriteOther | QFile::ExeOther;
    return info.ownerId() == ::getuid() && !(info.permissions() & Others);
#else
    return true;
#endif
}

void markFromInternet(const QString &path)
{
#if defined(Q_OS_WIN)
    const std::wstring stream = QDir::toNativeSeparators(path).toStdWString() + L":Zone.Identifier";
    const HANDLE h = ::CreateFileW(stream.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                   nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        const char zone[] = "[ZoneTransfer]\r\nZoneId=3\r\n";
        DWORD written = 0;
        ::WriteFile(h, zone, DWORD(sizeof(zone) - 1), &written, nullptr);
        ::CloseHandle(h);
    }
#elif defined(Q_OS_MACOS)
    const QByteArray value = QStringLiteral("0081;%1;P2P Chat;")
                                 .arg(QDateTime::currentSecsSinceEpoch(), 8, 16, QLatin1Char('0'))
                                 .toLatin1();
    ::setxattr(QFile::encodeName(path).constData(), "com.apple.quarantine", value.constData(), size_t(value.size()), 0,
               0);
#else
    Q_UNUSED(path) // pas d'équivalent répandu sous Linux
#endif
}

} // namespace Files
