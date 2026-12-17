// Synchronisation de dossiers : parcours (dans un autre fil, cf. setBackgroundScans) et surveillance (cf. syncengine.h)
#include "syncengine.h"

#include "folderfiles.h"
#include "ignorerules.h"

#include <QDateTime>
#include <QDir>

#include <vector>

namespace FolderSync {

namespace {

qint64 now()
{
    return QDateTime::currentMSecsSinceEpoch();
}

} // namespace

bool Engine::scanning(const QString &folderId) const
{
    const FolderState *s = state(folderId);
    return s && s->scanning;
}

bool Engine::watched(const QString &folderId) const
{
    const FolderState *s = state(folderId);
    return s && s->fullyWatched;
}

void Engine::beginScan(FolderState &s, bool pull)
{
    if (s.scanning) {
        s.scanAgain = true; // ce qui a bougé pendant ce parcours : vu au suivant
        s.pullAfter |= pull;
        return;
    }
    if (s.pulling) {
        s.again = true; // la passe finie, une autre suit, parcours compris
        return;
    }
    s.scanning = true;
    s.pullAfter = pull;
    s.lastScanAt = now();
    const quint64 scanId = m_nextScan++;
    s.scanId = scanId;
    const QString folderId = s.config.id, root = s.config.root;
    // Sur une copie de l'index : il ne change pas pendant le parcours (pas de passe d'application en même temps)
    const auto work = [root, snapshot = Index(*s.local), cancel = s.cancel] {
        return Scanner::scan(root, snapshot, IgnoreRules::forFolder(root), [cancel] { return bool(*cancel); });
    };
    emit pullStateChanged(folderId);
    if (!m_background) {
        scanDone(folderId, scanId, work());
        return;
    }
    // Le moteur attend la fin de ses parcours avant de disparaître (cf. ~Engine) : this reste valable
    m_scans.start([this, folderId, scanId, work] {
        const ScanResult result = work();
        QMetaObject::invokeMethod(
            this, [this, folderId, scanId, result] { scanDone(folderId, scanId, result); }, Qt::QueuedConnection);
    });
}

void Engine::scanDone(const QString &folderId, quint64 scanId, const ScanResult &result)
{
    FolderState *s = state(folderId);
    if (!s || !s->scanning || s->scanId != scanId)
        return; // dossier retiré entre-temps
    s->scanning = false;
    if (s->config.type != FolderType::ReceiveOnly) {
        const quint64 before = s->local->sequence();
        Scanner::apply(*s->local, result, now());
        if (s->local->sequence() != before || !result.changed.isEmpty())
            saveLocal(*s);
    }
    s->lastScan = result;
    updateWatches(*s);
    pump(); // nos changements annoncés
    const bool pull = s->pullAfter;
    s->pullAfter = false;
    if (s->scanAgain) {
        s->scanAgain = false;
        beginScan(*s, pull);
        return;
    }
    emit pullStateChanged(folderId);
    // Sans marque (démonté), rien n'est touché
    if (pull && result.error.isEmpty())
        planPull(*s);
}

// ---------------------------------------------------------------- Surveillance

void Engine::setWatching(bool on)
{
#ifdef Q_OS_WIN
    on = false; // un dossier surveillé ne pourrait plus être supprimé ni renommé : parcours réguliers seulement
#endif
    m_watching = on;
    for (auto &[id, s] : m_folders)
        updateWatches(*s);
}

void Engine::updateWatches(FolderState &s)
{
    if (!m_watching || !s.lastScan || !s.lastScan->error.isEmpty()) {
        unwatch(s);
        return;
    }
    const QStringList &dirs = s.lastScan->dirs;
    QSet<QString> wanted;
    for (int i = 0; i < dirs.size() && i < MaxWatchedDirs; ++i)
        wanted.insert(dirs.at(i).isEmpty() ? QDir::cleanPath(s.config.root) : diskPath(s.config.root, dirs.at(i)));
    const QSet<QString> current(s.watchedDirs.cbegin(), s.watchedDirs.cend());
    const QSet<QString> gone = current - wanted, added = wanted - current;
    if (!gone.isEmpty()) {
        m_watcher.removePaths(QStringList(gone.cbegin(), gone.cend()));
        for (const QString &p : gone)
            m_watchedBy.remove(p);
    }
    QSet<QString> failed;
    if (!added.isEmpty()) {
        const QStringList refused = m_watcher.addPaths(QStringList(added.cbegin(), added.cend()));
        failed = QSet<QString>(refused.cbegin(), refused.cend());
        for (const QString &p : added)
            if (!failed.contains(p))
                m_watchedBy.insert(p, s.config.id);
    }
    const QSet<QString> kept = (current - gone) + (added - failed);
    s.watchedDirs = QStringList(kept.cbegin(), kept.cend());
    s.fullyWatched = s.lastScan->complete && dirs.size() <= MaxWatchedDirs && failed.isEmpty();
}

void Engine::unwatch(FolderState &s)
{
    if (!s.watchedDirs.isEmpty())
        m_watcher.removePaths(s.watchedDirs);
    for (const QString &p : std::as_const(s.watchedDirs))
        m_watchedBy.remove(p);
    s.watchedDirs.clear();
    s.fullyWatched = false;
}

void Engine::periodicScans()
{
    const qint64 t = now();
    std::vector<QString> due;
    for (const auto &[id, s] : m_folders) {
        if (s->config.paused || s->scanning || s->pulling)
            continue;
        const qint64 every = s->fullyWatched ? WatchedScanMs : UnwatchedScanMs;
        if (t - s->lastScanAt >= every - 1000)
            due.push_back(id);
    }
    for (const QString &id : due)
        rescan(id);
}

} // namespace FolderSync
