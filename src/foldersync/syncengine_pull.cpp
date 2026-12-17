// Synchronisation de dossiers : application des changements des autres postes (cf. syncengine.h)
#include "syncengine.h"

#include "crypto.h"
#include "folderfiles.h"
#include "ignorerules.h"
#include "syncpath.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QStorageInfo>

#include <algorithm>
#include <limits>

namespace FolderSync {

namespace {

qint64 now()
{
    return QDateTime::currentMSecsSinceEpoch();
}

} // namespace

Engine::Job::~Job()
{
    if (tmp)
        tmp->close();
    if (!tmpPath.isEmpty())
        QFile::remove(tmpPath);
}

PullState Engine::pullState(const QString &folderId) const
{
    PullState out;
    const FolderState *s = state(folderId);
    if (!s)
        return out;
    out.active = s->pulling;
    out.needed = s->needed;
    out.neededBytes = s->neededBytes;
    for (auto it = s->problems.cbegin(); it != s->problems.cend(); ++it)
        out.problems << Refusal{it.key(), it->reason};
    std::sort(out.problems.begin(), out.problems.end(),
              [](const Refusal &a, const Refusal &b) { return a.path < b.path; });
    return out;
}

// ---------------------------------------------------------------- Passes

void Engine::schedulePull(const QString &folderId, int delayMs)
{
    m_pullSoon.insert(folderId);
    if (!m_pullTimer.isActive() || m_pullTimer.remainingTime() > delayMs)
        m_pullTimer.start(delayMs);
}

void Engine::pullNow(const QString &folderId)
{
    if (FolderState *s = state(folderId))
        startPull(*s);
}

void Engine::runPulls()
{
    const QSet<QString> ids = m_pullSoon;
    m_pullSoon.clear();
    for (const QString &id : ids)
        if (FolderState *s = state(id))
            startPull(*s);
}

void Engine::startPull(FolderState &s)
{
    if (s.pulling) {
        s.again = true;
        return;
    }
    if (s.config.paused || s.config.type == FolderType::SendOnly)
        return;
    // Nos changements d'abord : jamais écrasés sans avoir été vus (la passe suit le parcours, cf. scanDone)
    beginScan(s, true);
}

void Engine::planPull(FolderState &s)
{
    if (s.pulling || s.config.paused || s.config.type == FolderType::SendOnly)
        return;
    const qint64 t = now();
    if (t - s.lastPrune > PruneIntervalMs) {
        s.lastPrune = t;
        pruneVersions(s.config.root, t);
    }

    std::map<QString, const Index *> remotes;
    QSet<QString> connected;
    for (const QString &d : std::as_const(s.config.devices)) {
        const auto r = s.remote.find(d);
        if (r != s.remote.end())
            remotes[d] = r->second.get();
        if (shares(s.config.id, d))
            connected << d;
    }
    const IgnoreRules rules = IgnoreRules::forFolder(s.config.root);
    s.queue.clear();
    s.needed = 0;
    s.neededBytes = 0;
    QSet<QString> planned;
    for (const Action &a : plan(*s.local, remotes, connected)) {
        if (rules.ignoresFile(a.target.path))
            continue; // laissé de côté ici : ni remplacé, ni supprimé
        planned.insert(a.target.path);
        const auto p = s.problems.constFind(a.target.path);
        if (p != s.problems.cend() && p->retryAt > t)
            continue;
        s.queue << a;
        if (a.kind == Action::Fetch) {
            ++s.needed;
            s.neededBytes += a.target.size;
        }
    }
    for (auto it = s.problems.begin(); it != s.problems.end();) // plus à faire (changé ailleurs entre-temps)
        it = planned.contains(it.key()) ? std::next(it) : s.problems.erase(it);
    if (s.queue.isEmpty()) {
        emit pullStateChanged(s.config.id);
        return;
    }
    s.folded.clear();
    for (const FileEntry &e : s.local->entries())
        if (!e.deleted)
            s.folded.insert(foldedPath(e.path), e.path);
    s.pulling = true;
    s.again = false;
    emit pullStateChanged(s.config.id);
    nextAction(s);
}

void Engine::nextAction(FolderState &s)
{
    while (!s.queue.isEmpty()) {
        const Action a = s.queue.takeFirst();
        if (!unchangedSincePlan(s, a)) {
            s.again = true; // revu à la passe suivante
            continue;
        }
        if (a.kind == Action::Adopt) {
            applyAdopt(s, a);
        } else if (a.kind == Action::Delete) {
            applyDelete(s, a);
        } else if (!a.sources.isEmpty() && startFetch(s, a)) {
            return; // la suite quand il sera là
        }
    }
    // Fin de la passe
    s.pulling = false;
    if (s.changed) {
        s.changed = false;
        saveLocal(s);
        pump(); // annoncé aux autres postes
    }
    const QString id = s.config.id;
    if (s.again) {
        s.again = false;
        schedulePull(id, AgainDelayMs);
    } else if (!s.problems.isEmpty()) {
        qint64 first = std::numeric_limits<qint64>::max();
        for (const Problem &p : std::as_const(s.problems))
            first = qMin(first, p.retryAt);
        QTimer::singleShot(int(qBound<qint64>(0, first - now(), qint64(m_retryDelay))) + 10, this,
                           [this, id] { schedulePull(id, 0); });
    }
    emit pullStateChanged(id);
}

bool Engine::unchangedSincePlan(const FolderState &s, const Action &a) const
{
    const FileEntry *mine = s.local->entry(a.target.path);
    if (bool(mine) != a.base.has_value())
        return false;
    return !mine || (mine->version == a.base->version && mine->sameContent(*a.base));
}

void Engine::applied(FolderState &s, const FileEntry &entry)
{
    if (!s.local->recordReceived(entry)) {
        problem(s, entry.path, Texts::tr("trop de fichiers dans le dossier"));
        return;
    }
    s.changed = true;
    s.problems.remove(entry.path);
    if (entry.deleted)
        s.folded.remove(foldedPath(entry.path));
    else
        s.folded.insert(foldedPath(entry.path), entry.path);
    emit fileApplied(s.config.id, entry.path);
}

void Engine::problem(FolderState &s, const QString &path, const QString &why)
{
    s.problems.insert(path, Problem{now() + m_retryDelay, why});
}

void Engine::applyAdopt(FolderState &s, const Action &a)
{
    applied(s, a.target);
}

void Engine::applyDelete(FolderState &s, const Action &a)
{
    const QString &root = s.config.root, &path = a.target.path;
    // Changé ici depuis le parcours : le parcours suivant le verra (réception seule : nos changements ne comptent pas)
    if (s.config.type != FolderType::ReceiveOnly && !matchesDisk(root, path, s.local->entry(path))) {
        s.again = true;
        return;
    }
    const QFileInfo info(diskPath(root, path));
    if (info.isDir() && !isLink(info)) {
        problem(s, path, Texts::tr("un dossier porte ce nom"));
        return;
    }
    QString why;
    if (!keepVersion(root, path, now(), &why)) {
        problem(s, path, why);
        return;
    }
    removeEmptyParents(root, path);
    applied(s, a.target);
}

// ---------------------------------------------------------------- Récupérer un fichier

bool Engine::startFetch(FolderState &s, const Action &a)
{
    const QString &root = s.config.root, &path = a.target.path;
    const QString other = s.folded.value(foldedPath(path));
    if ((!other.isEmpty() && other != path) || existsWithOtherCase(root, path)) {
        problem(s, path, Texts::tr("même nom qu'un autre fichier, à la casse près (ils s'écraseraient sous Windows "
                                   "et macOS)"));
        return false;
    }
    QString why;
    if (prepareParent(root, path, &why).isEmpty()) {
        problem(s, path, why);
        return false;
    }
    const QFileInfo info(diskPath(root, path));
    if (isLink(info) || (info.exists() && !info.isFile())) {
        problem(s, path, Texts::tr("un dossier ou un lien porte ce nom"));
        return false;
    }
    const QString tmp = tempDir(root);
    if (tmp.isEmpty()) {
        problem(s, path, Texts::tr("impossible de créer %1").arg(QLatin1String(TempDirName)));
        return false;
    }
    const QStorageInfo storage(tmp);
    if (storage.isValid() && storage.bytesAvailable() >= 0 && storage.bytesAvailable() < a.target.size) {
        problem(s, path, Texts::tr("pas assez de place sur le disque"));
        return false;
    }
    s.job = std::make_unique<Job>();
    s.job->id = m_nextJob++;
    s.job->action = a;
    s.job->tmpPath = QDir(tmp).filePath(QString::fromLatin1(Crypto::randomBytes(8).toHex()));
    fetchHashes(s);
    return true;
}

Engine::FolderState *Engine::jobOf(const QString &folderId, quint64 jobId)
{
    FolderState *s = state(folderId);
    return s && s->job && s->job->id == jobId ? s : nullptr;
}

void Engine::fetchHashes(FolderState &s)
{
    Job &j = *s.job;
    if (j.sourceAt >= j.action.sources.size()) {
        failJob(s, Texts::tr("aucun poste n'a pu envoyer la liste des morceaux"));
        return;
    }
    const FileEntry &t = j.action.target;
    const QString folderId = s.config.id;
    const quint64 jobId = j.id;
    requestHashes(j.action.sources.at(j.sourceAt), folderId, t.path, t.blocksHash, FileEntry::blockCount(t.size),
                  [this, folderId, jobId](bool ok, const QList<QByteArray> &hashes) {
                      FolderState *s = jobOf(folderId, jobId);
                      if (!s)
                          return; // abandonné entre-temps
                      if (!ok) {
                          ++s->job->sourceAt;
                          fetchHashes(*s);
                          return;
                      }
                      startBlocks(*s, hashes);
                  });
}

void Engine::startBlocks(FolderState &s, const QList<QByteArray> &hashes)
{
    Job &j = *s.job;
    j.hashes = hashes;
    j.tmp = std::make_unique<QFile>(j.tmpPath);
    if (!j.tmp->open(QIODevice::WriteOnly | QIODevice::Truncate) || !j.tmp->resize(j.action.target.size)) {
        failJob(s, Texts::tr("écriture impossible (disque plein ?)"));
        return;
    }
    // Les morceaux que notre version a déjà (un fichier qui grandit, un passage modifié) : repris sur le disque
    const std::optional<FileEntry> &base = j.action.base;
    if (base && !base->deleted && !base->blocks.isEmpty() && matchesDisk(s.config.root, base->path, &*base)) {
        auto old = std::make_unique<QFile>(diskPath(s.config.root, base->path));
        if (old->open(QIODevice::ReadOnly)) {
            for (int i = 0; i < base->blocks.size(); ++i)
                j.reusable.insert(base->blocks.at(i), i);
            j.old = std::move(old);
        }
    }
    fillBlocks(s);
}

void Engine::fillBlocks(FolderState &s)
{
    Job &j = *s.job;
    while (j.next < j.hashes.size() && j.inFlight < MaxBlocksInFlight) {
        const int i = j.next++;
        const int from = j.old ? j.reusable.value(j.hashes.at(i), -1) : -1;
        if (from >= 0 && j.old->seek(qint64(from) * BlockBytes)) {
            const QByteArray data = j.old->read(BlockBytes);
            if (QCryptographicHash::hash(data, QCryptographicHash::Sha256) == j.hashes.at(i)) {
                if (!writeBlock(j, i, data)) {
                    failJob(s, Texts::tr("écriture impossible (disque plein ?)"));
                    return;
                }
                ++j.written;
                continue;
            }
        }
        requestOne(s, i);
    }
    if (j.written == j.hashes.size() && j.inFlight == 0)
        finishFetch(s);
}

void Engine::requestOne(FolderState &s, int index)
{
    Job &j = *s.job;
    const QStringList &sources = j.action.sources;
    const QString source = sources.at(j.rotate++ % sources.size());
    const QString folderId = s.config.id;
    const quint64 jobId = j.id;
    ++j.inFlight;
    requestBlock(source, folderId, j.action.target.path, index, j.hashes.at(index),
                 [this, folderId, jobId, index](bool ok, const QByteArray &data) {
                     FolderState *s = jobOf(folderId, jobId);
                     if (!s)
                         return;
                     Job &j = *s->job;
                     --j.inFlight;
                     if (!ok) {
                         // Un autre poste, ou le même plus tard (trop de demandes à la fois)
                         if (++j.attempts[index] >= 2 * j.action.sources.size()) {
                             failJob(*s, Texts::tr("un morceau n'a pu être reçu d'aucun poste"));
                             return;
                         }
                         requestOne(*s, index);
                         return;
                     }
                     if (!writeBlock(j, index, data)) {
                         failJob(*s, Texts::tr("écriture impossible (disque plein ?)"));
                         return;
                     }
                     ++j.written;
                     fillBlocks(*s);
                 });
}

bool Engine::writeBlock(Job &job, int index, const QByteArray &data)
{
    const qint64 at = qint64(index) * BlockBytes;
    const qint64 expected = qMin<qint64>(BlockBytes, job.action.target.size - at);
    return data.size() == expected && job.tmp->seek(at) && job.tmp->write(data) == data.size();
}

void Engine::finishFetch(FolderState &s)
{
    Job &j = *s.job;
    const Action a = j.action;
    const QString &root = s.config.root, &path = a.target.path;
    j.old.reset();
    if (!j.tmp->flush() || j.tmp->size() != a.target.size) {
        failJob(s, Texts::tr("écriture impossible (disque plein ?)"));
        return;
    }
    j.tmp->setFileTime(QDateTime::fromMSecsSinceEpoch(a.target.modifiedMs), QFileDevice::FileModificationTime);
    j.tmp->close();

    // Notre fichier a changé pendant la récupération : rien n'est remplacé, revu après un parcours
    const FileEntry *mine = s.local->entry(path);
    if (!unchangedSincePlan(s, a) || (s.config.type != FolderType::ReceiveOnly && !matchesDisk(root, path, mine))) {
        s.job.reset();
        s.again = true;
        nextAction(s);
        return;
    }
    QString why;
    if (prepareParent(root, path, &why).isEmpty()) { // rien n'a été remplacé par un lien entre-temps
        failJob(s, why);
        return;
    }
    const QString full = diskPath(root, path);
    if (a.conflict && mine && !mine->deleted && QFileInfo::exists(full)) {
        // Notre version perd : gardée à côté, elle sera annoncée comme un nouveau fichier
        const QString copy = conflictPath(root, path, mine->modifiedMs, m_transport.ownDevice());
        if (copy.isEmpty() || !QFile::rename(full, diskPath(root, copy))) {
            failJob(s, Texts::tr("impossible de garder la version en conflit"));
            return;
        }
        s.again = true;
    } else if (!keepVersion(root, path, now(), &why)) {
        failJob(s, why);
        return;
    }
    if (!QFile::rename(j.tmpPath, full)) {
        failJob(s, Texts::tr("impossible de mettre le fichier à sa place"));
        return;
    }
    FileEntry e = a.target;
    e.blocks = j.hashes;
    e.modifiedMs = QFileInfo(full).lastModified().toMSecsSinceEpoch(); // précision du système de fichiers
    s.job.reset();
    --s.needed;
    s.neededBytes -= e.size;
    applied(s, e);
    nextAction(s);
}

void Engine::failJob(FolderState &s, const QString &why)
{
    const QString path = s.job->action.target.path;
    s.job.reset(); // le fichier temporaire est effacé
    problem(s, path, why);
    nextAction(s);
}

} // namespace FolderSync
