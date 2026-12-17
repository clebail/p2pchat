#include "folderfiles.h"

#include "syncpath.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>

#include <algorithm>

namespace FolderSync {

namespace {

const QString StampFormat = QStringLiteral("yyyyMMdd-HHmmss");

QString parentOf(const QString &path)
{
    const int at = path.lastIndexOf(QLatin1Char('/'));
    return at < 0 ? QString() : path.left(at);
}

QString nameOf(const QString &path)
{
    return path.mid(path.lastIndexOf(QLatin1Char('/')) + 1);
}

// « notes.txt » -> (« notes », « .txt ») ; « .bashrc » n'a pas d'extension
std::pair<QString, QString> splitName(const QString &name)
{
    const int dot = name.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0)
        return {name, QString()};
    return {name.left(dot), name.mid(dot)};
}

// Au plus maxBytes octets en UTF-8, sans couper un caractère
QString truncatedUtf8(QString text, int maxBytes)
{
    while (!text.isEmpty() && text.toUtf8().size() > maxBytes) {
        text.chop(1);
        if (!text.isEmpty() && text.at(text.size() - 1).isHighSurrogate()) // Qt 5 : back() rend un QCharRef
            text.chop(1);
    }
    return text;
}

// base + suffix + ext tient dans un nom (MaxNameBytes)
QString fitName(const QString &base, const QString &suffix, const QString &ext)
{
    const int room = MaxNameBytes - (suffix + ext).toUtf8().size();
    return truncatedUtf8(base, qMax(1, room)) + suffix + ext;
}

bool present(const QFileInfo &info)
{
    return info.exists() || isLink(info);
}

// Les noms d'un dossier, tels qu'écrits (forme NFC, comme les chemins)
QStringList namesIn(const QString &dir)
{
    QStringList names = QDir(dir).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (QString &n : names)
        n = n.normalized(QString::NormalizationForm_C);
    return names;
}

// Un dossier interne (.p2pchat-…) à la racine : un vrai dossier, créé au besoin ; vide si c'est un lien
QString internalDir(const QString &root, const char *name)
{
    const QString dir = QDir(root).filePath(QLatin1String(name));
    const QFileInfo info(dir);
    if (isLink(info) || (info.exists() && !info.isDir()))
        return {};
    if (!QDir().mkpath(dir))
        return {};
    return dir;
}

} // namespace

bool isLink(const QFileInfo &info)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
    return info.isSymbolicLink() || info.isJunction();
#elif QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return info.isSymbolicLink();
#elif defined(Q_OS_WIN)
    // Sous Windows avec Qt 5, isSymLink vaut aussi pour les raccourcis (.lnk), qui sont des fichiers ordinaires
    return info.isSymLink() && info.suffix().compare(QLatin1String("lnk"), Qt::CaseInsensitive) != 0;
#else
    return info.isSymLink();
#endif
}

QString diskPath(const QString &root, const QString &path)
{
    return QDir(root).filePath(path);
}

bool matchesDisk(const QString &root, const QString &path, const FileEntry *entry)
{
    const QFileInfo info(diskPath(root, path));
    if (!entry || entry->deleted)
        return !present(info);
    return info.isFile() && !isLink(info) && info.size() == entry->size &&
           info.lastModified().toMSecsSinceEpoch() == entry->modifiedMs;
}

QString prepareParent(const QString &root, const QString &path, QString *why)
{
    const auto refuse = [why](const QString &reason) {
        if (why)
            *why = reason;
        return QString();
    };
    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    if (canonicalRoot.isEmpty())
        return refuse(Texts::tr("dossier introuvable"));
    const QString parent = parentOf(path);
    QString current = root;
    if (!parent.isEmpty()) {
        const QStringList names = parent.split(QLatin1Char('/'));
        for (const QString &name : names) {
            const QString next = QDir(current).filePath(name);
            const QFileInfo info(next);
            if (isLink(info))
                return refuse(Texts::tr("un dossier du chemin est un lien"));
            if (info.exists()) {
                if (!info.isDir())
                    return refuse(Texts::tr("un fichier porte le nom d'un dossier du chemin"));
                if (!namesIn(current).contains(name))
                    return refuse(Texts::tr("un dossier du chemin porte le même nom, à la casse près"));
            } else if (!QDir(current).mkdir(name)) {
                return refuse(Texts::tr("impossible de créer le dossier"));
            }
            current = next;
        }
    }
    // Rien n'a pu être remplacé par un lien entre-temps : le dossier est bien dans la racine
    const QString expected = parent.isEmpty() ? canonicalRoot : QDir(canonicalRoot).filePath(parent);
    if (QFileInfo(current).canonicalFilePath().normalized(QString::NormalizationForm_C) !=
        expected.normalized(QString::NormalizationForm_C))
        return refuse(Texts::tr("un dossier du chemin est un lien"));
    return current;
}

bool existsWithOtherCase(const QString &root, const QString &path)
{
    const QFileInfo info(diskPath(root, path));
    if (!present(info))
        return false;
    return !namesIn(QDir(root).filePath(parentOf(path))).contains(nameOf(path));
}

QString conflictPath(const QString &root, const QString &path, qint64 modifiedMs, const QString &device)
{
    QString tag;
    for (const QChar c : device) {
        if (tag.size() >= 8)
            break;
        if ((c >= QLatin1Char('a') && c <= QLatin1Char('z')) || (c >= QLatin1Char('0') && c <= QLatin1Char('9')))
            tag += c;
        else if (c >= QLatin1Char('A') && c <= QLatin1Char('Z'))
            tag += c.toLower();
    }
    if (tag.isEmpty())
        tag = QStringLiteral("poste");
    const QString stamp = QDateTime::fromMSecsSinceEpoch(modifiedMs).toString(StampFormat);
    const auto [base, ext] = splitName(nameOf(path));
    const QString parent = parentOf(path);
    for (int n = 1; n < 1000; ++n) {
        QString suffix = QStringLiteral(".sync-conflict-%1-%2").arg(stamp, tag);
        if (n > 1)
            suffix += QStringLiteral("-%1").arg(n);
        const QString name = fitName(base, suffix, ext);
        const QString candidate = parent.isEmpty() ? name : parent + QLatin1Char('/') + name;
        if (checkPath(candidate) != candidate)
            return {};
        if (!present(QFileInfo(diskPath(root, candidate))))
            return candidate;
    }
    return {};
}

bool keepVersion(const QString &root, const QString &path, qint64 nowMs, QString *why)
{
    const auto refuse = [why](const QString &reason) {
        if (why)
            *why = reason;
        return false;
    };
    const QString source = diskPath(root, path);
    const QFileInfo info(source);
    if (!present(info))
        return true;
    if (isLink(info) || !info.isFile())
        return refuse(Texts::tr("ce n'est pas un fichier ordinaire"));
    const QString versions = internalDir(root, VersionsDirName);
    if (versions.isEmpty())
        return refuse(Texts::tr("impossible de créer %1").arg(QLatin1String(VersionsDirName)));
    const QString dir = QDir(versions).filePath(parentOf(path));
    if (!QDir().mkpath(dir))
        return refuse(Texts::tr("impossible de créer %1").arg(QLatin1String(VersionsDirName)));
    const QString stamp = QDateTime::fromMSecsSinceEpoch(nowMs).toString(StampFormat);
    const auto [base, ext] = splitName(nameOf(path));
    for (int n = 1; n < 1000; ++n) {
        const QString suffix = n == 1 ? QLatin1Char('~') + stamp : QStringLiteral("~%1-%2").arg(stamp).arg(n);
        const QString target = QDir(dir).filePath(fitName(base, suffix, ext));
        if (present(QFileInfo(target)))
            continue;
        if (!QFile::rename(source, target))
            return refuse(Texts::tr("impossible de mettre l'ancienne version de côté"));
        return true;
    }
    return refuse(Texts::tr("impossible de mettre l'ancienne version de côté"));
}

int pruneVersions(const QString &root, qint64 nowMs)
{
    const QString versions = QDir(root).filePath(QLatin1String(VersionsDirName));
    const QFileInfo info(versions);
    if (isLink(info) || !info.isDir())
        return 0;
    static const QRegularExpression stampIn(QStringLiteral("~(\\d{8}-\\d{6})(?:-\\d+)?(?:\\.[^.]*)?$"));
    const qint64 limit = nowMs - qint64(KeptVersionsDays) * 24 * 3600 * 1000;
    int removed = 0;
    QStringList dirs;
    QDirIterator it(versions, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories); // sans suivre les liens
    while (it.hasNext()) {
        it.next();
        const QFileInfo f = it.fileInfo();
        if (f.isDir() && !isLink(f)) {
            dirs << f.filePath();
            continue;
        }
        const auto match = stampIn.match(f.fileName());
        QDateTime kept = match.hasMatch() ? QDateTime::fromString(match.captured(1), StampFormat) : QDateTime();
        if (!kept.isValid())
            kept = f.lastModified();
        if (kept.toMSecsSinceEpoch() < limit && QFile::remove(f.filePath()))
            ++removed;
    }
    std::sort(dirs.begin(), dirs.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
    for (const QString &d : dirs)
        QDir().rmdir(d); // seulement vide
    return removed;
}

void removeEmptyParents(const QString &root, const QString &path)
{
    for (QString dir = parentOf(path); !dir.isEmpty(); dir = parentOf(dir)) {
        const QFileInfo info(diskPath(root, dir));
        if (isLink(info) || !QDir(root).rmdir(dir))
            break;
    }
}

QString tempDir(const QString &root)
{
    return internalDir(root, TempDirName);
}

void clearTemp(const QString &root)
{
    const QString dir = QDir(root).filePath(QLatin1String(TempDirName));
    const QFileInfo info(dir);
    if (isLink(info))
        QFile::remove(dir); // le lien seul, jamais ce qu'il désigne
    else if (info.isDir())
        QDir(dir).removeRecursively();
}

} // namespace FolderSync
