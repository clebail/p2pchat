#include "folderscanner.h"

#include "folderfiles.h"
#include "ignorerules.h"
#include "syncpath.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>

namespace FolderSync {

namespace {

struct Found
{
    QString path; // canonique
    QString disk; // chemin complet
    qint64 size = 0;
    qint64 modifiedMs = 0;
};

bool under(const QString &path, const QStringList &dirs)
{
    for (const QString &dir : dirs)
        if (dir.isEmpty() || path.startsWith(dir + QLatin1Char('/')))
            return true;
    return false;
}

} // namespace

bool Scanner::prepare(const QString &root, QString *error)
{
    const QString marker = QDir(root).filePath(QLatin1String(MarkerName));
    if (!QDir().mkpath(root) || !QFileInfo(root).isDir()) {
        if (error)
            *error = Texts::tr("impossible de créer le dossier");
        return false;
    }
    if (QFileInfo::exists(marker))
        return true;
    QFile f(marker);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error)
            *error = Texts::tr("impossible d'écrire dans le dossier");
        return false;
    }
    f.write("P2P Chat : dossier synchronisé. Sans ce fichier, la synchronisation s'arrête (dossier démonté ?).\n");
    return true;
}

ScanResult Scanner::scan(const QString &root, const Index &index, const IgnoreRules &rules,
                         const std::function<bool()> &cancelled)
{
    ScanResult result;
    const auto stop = [&cancelled] { return cancelled && cancelled(); };
    if (!QFileInfo(root).isDir()) {
        result.error = Texts::tr("dossier introuvable");
        result.complete = false;
        return result;
    }
    if (!QFileInfo(QDir(root).filePath(QLatin1String(MarkerName))).isFile()) {
        result.error = Texts::tr("le dossier n'a plus sa marque (%1) : démonté, ou remplacé ?")
                           .arg(QLatin1String(MarkerName));
        result.complete = false;
        return result;
    }

    // 1. Parcours : rien n'est lu
    QList<Found> found;
    QStringList skippedDirs; // illisibles ou refusés : rien n'y est annoncé supprimé
    QStringList pending{QString()};
    while (!pending.isEmpty() && result.complete) {
        const QString dir = pending.takeLast();
        const QDir d(dir.isEmpty() ? root : QDir(root).filePath(dir));
        if (!d.isReadable()) {
            result.refused << Refusal{dir, Texts::tr("dossier illisible")};
            skippedDirs << dir;
            continue;
        }
        result.dirs << dir;
        const QFileInfoList list =
            d.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &info : list) {
            if (stop()) {
                result.complete = false;
                break;
            }
            const QString raw = dir.isEmpty() ? info.fileName() : dir + QLatin1Char('/') + info.fileName();
            const QString normalized = raw.normalized(QString::NormalizationForm_C);
            const bool link = isLink(info);
            const bool isDir = info.isDir() && !link;
            if (rules.ignores(normalized, isDir)) // les noms réservés à P2P Chat compris
                continue;
            if (link) {
                result.refused << Refusal{raw, Texts::tr("lien symbolique (non suivi)")};
                continue;
            }
            QString why;
            const QString canonical = checkPath(raw, &why);
#ifndef Q_OS_MACOS
            // macOS retrouve un nom quelle que soit sa forme Unicode ; ailleurs, le nom écrit sur le disque doit être
            // celui de l'index
            if (!canonical.isEmpty() && canonical != raw)
                why = Texts::tr("nom pas en Unicode normalisé (NFC)");
#endif
            if (canonical.isEmpty() || canonical != normalized || !why.isEmpty()) {
                result.refused << Refusal{raw, why};
                if (isDir)
                    skippedDirs << normalized;
                continue;
            }
            if (isDir) {
                pending << canonical;
                continue;
            }
            if (!info.isFile()) {
                result.refused << Refusal{raw, Texts::tr("fichier spécial")};
                continue;
            }
            if (found.size() >= MaxEntries) {
                result.complete = false;
                result.refused << Refusal{raw, Texts::tr("trop de fichiers dans le dossier")};
                break;
            }
            found << Found{canonical, info.absoluteFilePath(), info.size(), info.lastModified().toMSecsSinceEpoch()};
        }
    }

    // 2. Noms qui ne diffèrent que par la casse : un seul est gardé
    const auto known = [&index](const QString &path) {
        const FileEntry *e = index.entry(path);
        return e && !e->deleted;
    };
    QHash<QString, int> byFolded;
    QList<Found> kept;
    QSet<QString> seen;
    for (const Found &f : std::as_const(found)) {
        const QString folded = foldedPath(f.path);
        const auto it = byFolded.constFind(folded);
        if (it == byFolded.cend()) {
            byFolded.insert(folded, int(kept.size()));
            kept << f;
            continue;
        }
        Found &first = kept[it.value()];
        const QString reason =
            Texts::tr("même nom qu'un autre, à la casse près (ils s'écraseraient sous Windows et macOS)");
        if (known(f.path) && !known(first.path)) {
            result.refused << Refusal{first.path, reason};
            first = f;
        } else {
            result.refused << Refusal{f.path, reason};
        }
    }

    // 3. Lecture de ce qui a changé
    for (const Found &f : std::as_const(kept)) {
        if (stop()) {
            result.complete = false;
            break;
        }
        ++result.files;
        seen.insert(f.path);
        const FileEntry *e = index.entry(f.path);
        if (e && !e->deleted && e->size == f.size && e->modifiedMs == f.modifiedMs)
            continue;
        QFile file(f.disk);
        if (!file.open(QIODevice::ReadOnly)) {
            result.refused << Refusal{f.path, Texts::tr("fichier illisible")};
            continue;
        }
        FileEntry entry;
        entry.path = f.path;
        entry.modifiedMs = f.modifiedMs;
        qint64 read = 0;
        bool interrupted = false;
        while (!file.atEnd()) {
            if (stop()) {
                interrupted = true;
                break;
            }
            const QByteArray block = file.read(BlockBytes);
            if (block.isEmpty())
                break;
            read += block.size();
            entry.blocks << QCryptographicHash::hash(block, QCryptographicHash::Sha256);
        }
        file.close();
        result.hashedBytes += read;
        if (interrupted) {
            result.complete = false;
            break;
        }
        // Modifié pendant la lecture (taille ou date) : les empreintes ne correspondent à aucune version
        const QFileInfo after(f.disk);
        if (read != f.size || after.size() != f.size || after.lastModified().toMSecsSinceEpoch() != f.modifiedMs ||
            entry.blocks.size() != FileEntry::blockCount(f.size)) {
            result.busy << f.path;
            continue;
        }
        entry.size = read;
        entry.blocksHash = FileEntry::hashOf(entry.blocks);
        result.changed << entry;
    }

    // 4. Supprimés : seulement après un parcours complet
    if (result.complete)
        for (const FileEntry &e : index.entries())
            if (!e.deleted && !seen.contains(e.path) && !under(e.path, skippedDirs) &&
                !rules.ignoresFile(e.path))
                result.deleted << e.path;
    return result;
}

bool Scanner::apply(Index &index, const ScanResult &result, qint64 nowMs)
{
    for (const FileEntry &e : result.changed)
        if (!index.recordLocal(e, nowMs))
            return false;
    for (const QString &path : result.deleted)
        index.recordDeleted(path, nowMs);
    return true;
}

} // namespace FolderSync
