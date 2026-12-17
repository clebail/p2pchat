#include "groupnode.h"
#include "groupnode_p.h"

#include "peerconnection.h"
#include "vault.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QFile>
#include <QPointer>
#include <QtEndian>

#include <algorithm>
#include <thread>

// GroupNode : fichiers joints (annonces, morceaux, sources, reprise) (le reste de GroupNode : groupnode.cpp)

using GroupNodePrivate::now;

// ---------------------------------------------------------------- Fichiers

void GroupNode::setFilesDir(const QString &dir)
{
    const Vault *vault = Vault::current();
    m_files = std::make_unique<Files::FileStore>(dir, vault ? vault->key("files") : QByteArray());
    m_files->cleanup(now());
    m_lastCleanup = now();
    m_legacyFiles = m_files->legacyFiles();
    sealNextLegacyFile();
}

void GroupNode::sealNextLegacyFile()
{
    // Fichiers d'avant le coffre : chiffrés un par un, hors du fil principal (jusqu'à 100 Mo chacun)
    while (!m_legacyFiles.isEmpty()) {
        const Files::FileStore::SealJob job = m_files->sealJob(m_legacyFiles.takeFirst());
        if (job.id.isEmpty())
            continue;
        Files::FileStore *store = m_files.get();
        QPointer<GroupNode> self(this);
        std::thread([self, store, job] {
            const QString sealed = Files::FileStore::runSealJob(job);
            // De retour dans le fil principal ; rien si le groupe (et son magasin) a disparu entre-temps
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [self, store, job, sealed] {
                    if (!self || self->m_files.get() != store) {
                        QFile::remove(sealed);
                        return;
                    }
                    store->commitSealJob(job, sealed);
                    self->sealNextLegacyFile();
                },
                Qt::QueuedConnection);
        }).detach();
        return;
    }
}

std::optional<Files::FileInfo> GroupNode::verifiedFile(const QJsonObject &msg, bool mine) const
{
    return Protocol::Message::verifiedFile(msg, authorKey(msg, mine));
}

QJsonObject GroupNode::sendFile(const QString &path, const QString &caption, const QString &replyTo, QString *error)
{
    if (!canSend()) {
        if (error)
            *error = tr("pas de conversation, ou réseau pas encore prêt");
        return {};
    }
    const auto info = m_files->import(path, error);
    if (!info)
        return {};
    m_fileInfos.insert(info->id(), *info);
    advertiseFiles({info->id()}); // avant l'annonce : ceux qui la reçoivent savent à qui le demander
    return sendMessage(caption, {replyTo, {}, info->toJson()});
}

void GroupNode::noteFileAnnounce(const QJsonObject &msg, bool mine)
{
    if (!msg.contains("f"))
        return;
    const auto info = verifiedFile(msg, mine);
    if (!info)
        return;
    const QString id = info->id();
    const bool known = m_fileInfos.contains(id);
    if (mine || !known)
        m_fileInfos.insert(id, *info);
    if (mine)
        return;
    noteSheet(msg.value("a").toString(), *info);
    // Petit fichier récent, ou téléchargement interrompu : on le (re)prend sans attendre de clic. Compté à son auteur
    // même déjà là : au démarrage, l'historique relu redonne le compte
    const qint64 ts = Protocol::Message::timestamp(msg), cutoff = now() - Files::RetentionMs;
    bool automatic = ts >= cutoff && info->size <= Files::AutoDownloadBytes;
    const QString author = msg.value("a").toString();
    if (automatic && !known && !m_group.isMyDevice(author)) {
        Usage &usage = m_autoFiles[limitedAs(author)];
        if (usage.bytes + info->size > m_limits.autoFiles)
            usage.dropBefore(cutoff);
        automatic = usage.bytes + info->size <= m_limits.autoFiles;
        if (automatic)
            usage.add(ts, info->size);
        else
            m_notAutomatic.insert(id); // annoncé de nouveau : toujours sur un clic
    }
    if (m_files->has(id) || m_downloads.contains(id))
        return;
    const bool interrupted = m_files->received(id).count(true) > 0;
    if (interrupted || (automatic && !m_notAutomatic.contains(id)))
        download(id);
}

void GroupNode::noteSheet(const QString &author, const Files::FileInfo &info)
{
    const QString id = info.id();
    if (m_files->has(id))
        return; // entier, donc vérifié : plus rien à départager
    for (const Files::FileInfo &f : m_falseSheets.value(id))
        if (f.sameContent(info))
            return;
    auto &sheets = m_sheets[id];
    const bool fresh = std::none_of(sheets.cbegin(), sheets.cend(),
                                    [&](const Files::FileInfo &f) { return f.sameContent(info); });
    sheets.insert(author, info);
    const auto d = m_downloads.find(id);
    if (!fresh || d == m_downloads.end() || !contested(id))
        return;
    // Ceux qu'on a écartés l'étaient peut-être à cause d'une fausse fiche
    d->bad.clear();
    d->inFlight.clear();
    d->sole.clear();
    QTimer::singleShot(0, this, &GroupNode::pumpDownloads);
}

bool GroupNode::contested(const QString &fileId) const
{
    const auto sheets = m_sheets.constFind(fileId);
    if (sheets == m_sheets.cend() || sheets->size() < 2)
        return false;
    const Files::FileInfo &first = *sheets->cbegin();
    return std::any_of(sheets->cbegin(), sheets->cend(),
                       [&](const Files::FileInfo &f) { return !f.sameContent(first); });
}

Files::FileStore::ChunkResult GroupNode::writeChunk(const QString &peer, const QString &fileId, int index,
                                                    const QByteArray &data)
{
    using Result = Files::FileStore::ChunkResult;
    const Result result = m_files->writeChunk(fileId, index, data);
    Download &d = m_downloads[fileId];
    if (result != Result::Rejected || !contested(fileId) || d.sole != peer)
        return result;
    // Pas un morceau de la fiche suivie : d'une autre, que cette source n'a pas encore démentie ?
    if (const auto followed = m_files->info(fileId))
        d.refuted << *followed;
    const QByteArray hash = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
    for (const Files::FileInfo &sheet : m_sheets.value(fileId)) {
        if (sheet.chunkSize(index) != data.size() || sheet.chunkHashes.at(index) != hash
            || std::any_of(d.refuted.cbegin(), d.refuted.cend(),
                           [&](const Files::FileInfo &f) { return f.sameContent(sheet); }))
            continue;
        if (!m_files->changeSheet(sheet))
            return result;
        d.inFlight.clear(); // l'autre fiche n'a peut-être pas les mêmes morceaux
        return m_files->writeChunk(fileId, index, data);
    }
    d.sole.clear();
    return result;
}

void GroupNode::dropFalseSheet(const QString &fileId, const Files::FileInfo &sheet)
{
    m_falseSheets[fileId] << sheet;
    auto &sheets = m_sheets[fileId];
    for (auto it = sheets.begin(); it != sheets.end();)
        it = it->sameContent(sheet) ? sheets.erase(it) : std::next(it);
    m_downloads.remove(fileId);
    if (sheets.isEmpty()) {
        m_sheets.remove(fileId);
        m_notAutomatic.insert(fileId); // seule fiche connue, et fausse : abandon
        return;
    }
    m_fileInfos.insert(fileId, *sheets.cbegin());
    download(fileId);
}

void GroupNode::download(const QString &fileId)
{
    const auto it = m_fileInfos.constFind(fileId);
    if (it == m_fileInfos.cend() || m_files->has(fileId) || m_downloads.contains(fileId))
        return;
    QString error;
    if (!m_files->begin(*it, &error)) {
        qWarning().noquote() << "[fichiers] téléchargement impossible :" << error;
        return;
    }
    m_downloads.insert(fileId, {});
    emit fileChanged(fileId);
    pumpDownloads();
}

void GroupNode::cancelDownload(const QString &fileId)
{
    if (!m_downloads.remove(fileId))
        return;
    if (!m_files->has(fileId))
        m_files->remove(fileId);
    emit fileChanged(fileId);
}

std::optional<Files::FileInfo> GroupNode::announcedFile(const QString &fileId) const
{
    const auto info = m_fileInfos.constFind(fileId);
    return info != m_fileInfos.cend() ? std::optional<Files::FileInfo>(*info) : std::nullopt;
}

GroupNode::FileState GroupNode::fileState(const QString &fileId) const
{
    FileState state;
    const auto info = m_fileInfos.constFind(fileId);
    if (info == m_fileInfos.cend() && !m_files->has(fileId))
        return state;
    state.total = info != m_fileInfos.cend() ? info->chunkCount() : 0;
    if (m_files->has(fileId)) {
        state.kind = FileState::Complete;
        state.received = state.total;
        return state;
    }
    const QBitArray have = m_files->received(fileId);
    state.received = have.count(true);
    if (!have.isEmpty())
        state.total = have.size(); // de la fiche suivie (cf. contested)
    const auto d = m_downloads.constFind(fileId);
    if (d == m_downloads.cend()) {
        state.kind = FileState::NotDownloaded;
    } else if (!d->inFlight.isEmpty()) {
        state.kind = FileState::Downloading;
        for (const Request &r : d->inFlight)
            if (!state.sources.contains(r.source))
                state.sources << r.source;
    } else {
        state.kind = FileState::Waiting; // aucun membre connecté ne l'a pour l'instant
    }
    return state;
}

bool GroupNode::peerHasChunk(const QString &peer, const QString &fileId, int chunk) const
{
    const auto files = m_peerFiles.constFind(peer);
    if (files == m_peerFiles.cend())
        return false;
    const auto have = files->constFind(fileId);
    if (have == files->cend())
        return false;
    return have->isEmpty() || (chunk < have->size() && have->testBit(chunk)); // vide : fichier complet
}

void GroupNode::advertiseFiles(const QStringList &ids, PeerConnection *only)
{
    QJsonArray files;
    for (const QString &id : ids) {
        if (m_files->has(id)) {
            files.append(QJsonObject{{"f", id}, {"have", "all"}});
        } else {
            // Fiches contradictoires : des morceaux peut-être faux, qui nous feraient écarter comme source
            const QBitArray have = contested(id) ? QBitArray() : m_files->received(id);
            if (have.count(true) == 0)
                continue;
            QString bits(have.size(), QLatin1Char('0'));
            for (int i = 0; i < have.size(); ++i)
                if (have.testBit(i))
                    bits[i] = QLatin1Char('1');
            files.append(QJsonObject{{"f", id}, {"have", bits}});
        }
    }
    if (files.isEmpty())
        return;
    const QJsonObject msg{{"t", "file-have"}, {"files", files}};
    if (only)
        only->send(msg);
    else
        for (PeerConnection *p : activePeers(Protocol::FilesVersion))
            p->send(msg);
}

void GroupNode::onFileHave(PeerConnection *c, const QJsonObject &o)
{
    const QString peer = m_active.key(c);
    if (peer.isEmpty())
        return;
    auto &known = m_peerFiles[peer];
    for (const QJsonValue &v : o.value("files").toArray()) {
        const QJsonObject f = v.toObject();
        const QString id = f.value("f").toString();
        if (!Protocol::isHexDigest(id) || (known.size() >= 5000 && !known.contains(id)))
            continue; // garde-fou : un membre ne peut pas nous faire tout retenir
        const QString have = f.value("have").toString();
        if (have == QLatin1String("all")) {
            known.insert(id, QBitArray());
        } else if (have.size() <= Files::FileInfo::expectedChunks(Files::MaxFileBytes)) {
            QBitArray bits(have.size());
            for (int i = 0; i < have.size(); ++i)
                bits.setBit(i, have.at(i) == QLatin1Char('1'));
            known.insert(id, bits);
        }
    }
    pumpDownloads();
}

void GroupNode::onFileWant(PeerConnection *c, const QJsonObject &o)
{
    const QString peer = m_active.key(c);
    if (peer.isEmpty())
        return;
    auto &queue = m_serveQueue[peer];
    const QPair<QString, int> request{o.value("f").toString(), o.value("i").toInt(-1)};
    if (queue.size() < 8 && !queue.contains(request)) // il ne demande qu'un morceau à la fois
        queue.append(request);
    serveQueued();
}

void GroupNode::serveQueued()
{
    for (auto it = m_serveQueue.begin(); it != m_serveQueue.end();) {
        PeerConnection *c = m_active.value(it.key());
        if (!c) {
            it = m_serveQueue.erase(it);
            continue;
        }
        // Un morceau à la fois, et seulement quand la connexion a écoulé son retard : les messages passent
        if (!it->isEmpty() && c->pendingBytes() < m_timing.fileBacklogBytes) {
            const QPair<QString, int> request = it->takeFirst();
            const QByteArray data = m_files->readChunk(request.first, request.second);
            if (data.isEmpty()) {
                c->send({{"t", "file-none"}, {"f", request.first}});
            } else if (c->peerVersion() >= Protocol::BinaryVersion) { // brut : un tiers de moins qu'en base64
                char index[4];
                qToBigEndian<quint32>(quint32(request.second), index);
                c->sendBinary(Protocol::FileChunkFrame,
                              QByteArray::fromHex(request.first.toLatin1()) + QByteArray(index, 4) + data);
            } else {
                c->send({{"t", "file-chunk"}, {"f", request.first}, {"i", request.second},
                         {"d", Protocol::toB64(data)}});
            }
        }
        it = it->isEmpty() ? m_serveQueue.erase(it) : std::next(it);
    }
}

void GroupNode::onFileChunk(PeerConnection *c, const QJsonObject &o)
{
    handleChunk(c, o.value("f").toString(), o.value("i").toInt(-1), Protocol::fromB64(o.value("d")));
}

void GroupNode::onBinary(PeerConnection *c, quint8 type, const QByteArray &payload)
{
    if (type == Protocol::FolderHashesFrame || type == Protocol::FolderBlockFrame) {
        if (m_group.isMyDevice(c->peerOnion())) // dossiers synchronisés entre nos postes (cf. syncengine.h)
            emit selfBinary(c->peerOnion(), type, payload);
        return;
    }
    if (type != Protocol::FileChunkFrame || payload.size() < 36)
        return; // type inconnu (version plus récente) : ignoré
    ++m_binaryChunks;
    const QString id = QString::fromLatin1(payload.left(32).toHex());
    const int index = int(qFromBigEndian<quint32>(payload.constData() + 32));
    handleChunk(c, id, index, payload.mid(36));
}

void GroupNode::handleChunk(PeerConnection *c, const QString &id, int index, const QByteArray &data)
{
    const QString peer = m_active.key(c);
    const auto it = m_downloads.find(id);
    if (peer.isEmpty() || it == m_downloads.end())
        return;
    const auto req = std::find_if(it->inFlight.begin(), it->inFlight.end(),
                                  [&](const Request &r) { return r.source == peer && r.chunk == index; });
    if (req == it->inFlight.end())
        return; // pas demandé (ou plus attendu)
    const qint64 took = now() - req->at;
    it->inFlight.erase(req);
    const auto followed = m_files->info(id);
    switch (data.size() > Files::ChunkBytes ? Files::FileStore::ChunkResult::Rejected
                                            : writeChunk(peer, id, index, data)) {
    case Files::FileStore::ChunkResult::Accepted: {
        // Débit de cette source (moyenne glissante), et le même morceau demandé ailleurs n'est plus attendu
        const double ms = double(std::max<qint64>(took, 1));
        m_chunkMs[peer] = m_chunkMs.contains(peer) ? 0.7 * m_chunkMs.value(peer) + 0.3 * ms : ms;
        it->inFlight.erase(std::remove_if(it->inFlight.begin(), it->inFlight.end(),
                                          [&](const Request &r) { return r.chunk == index; }),
                           it->inFlight.end());
        // Notre progression : nous devenons source pour les autres
        if (++it->sinceAnnounce >= 8 || now() - it->announcedAt > 5000) {
            it->sinceAnnounce = 0;
            it->announcedAt = now();
            advertiseFiles({id});
        }
        break;
    }
    case Files::FileStore::ChunkResult::Duplicate:
        break;
    case Files::FileStore::ChunkResult::Completed:
        m_downloads.erase(it);
        m_sheets.remove(id);
        m_falseSheets.remove(id);
        if (const auto sheet = m_files->info(id))
            m_fileInfos.insert(id, *sheet); // la vraie
        advertiseFiles({id}); // les autres peuvent désormais le demander aussi à nous
        break;
    case Files::FileStore::ChunkResult::Rejected:
        qWarning().noquote() << "[fichiers] morceau faux reçu de" << peer.left(8) << ": source écartée";
        it->bad.insert(peer);
        dropRequests(peer, id);
        break;
    case Files::FileStore::ChunkResult::FalseSheet: {
        qWarning().noquote() << "[fichiers] fiche fausse : le fichier n'a pas l'empreinte annoncée";
        // Suivie à la fin : celle d'avant ce morceau, sauf s'il a fait changer de fiche
        auto &sheets = m_sheets[id];
        const QByteArray hash = QCryptographicHash::hash(data, QCryptographicHash::Sha256);
        std::optional<Files::FileInfo> last = followed;
        if (!last || last->chunkHashes.value(index) != hash)
            for (const Files::FileInfo &s : std::as_const(sheets))
                if (s.chunkHashes.value(index) == hash)
                    last = s;
        if (last)
            dropFalseSheet(id, *last);
        else
            m_downloads.remove(id);
        break;
    }
    case Files::FileStore::ChunkResult::Unknown:
        m_downloads.erase(it); // fiche perdue (magasin vidé) : abandon
        break;
    }
    emit fileChanged(id);
    pumpDownloads();
}

void GroupNode::onFileNone(PeerConnection *c, const QJsonObject &o)
{
    const QString peer = m_active.key(c);
    const QString id = o.value("f").toString();
    if (peer.isEmpty())
        return;
    if (m_peerFiles.contains(peer))
        m_peerFiles[peer].remove(id);
    dropRequests(peer, id);
    // Sans délai, « je ne l'ai pas » suivi de « je l'ai » ferait repartir toutes ses demandes pour une seule réponse :
    // le double à chaque tour, jusqu'à nous bloquer
    if (const auto d = m_downloads.find(id); d != m_downloads.end()) {
        d->refusedUntil.insert(peer, now() + m_timing.fileRequestTimeoutMs);
        if (d->sole == peer)
            d->sole.clear();
    }
    pumpDownloads();
}

void GroupNode::dropRequests(const QString &peer, const QString &fileId)
{
    for (auto it = m_downloads.begin(); it != m_downloads.end(); ++it) {
        if (!fileId.isEmpty() && it.key() != fileId)
            continue;
        const auto before = it->inFlight.size();
        it->inFlight.erase(std::remove_if(it->inFlight.begin(), it->inFlight.end(),
                                          [&](const Request &r) { return r.source == peer; }),
                           it->inFlight.end());
        if (it->inFlight.size() != before)
            emit fileChanged(it.key());
    }
}

void GroupNode::pumpDownloads()
{
    // Morceaux en vol par membre, tous fichiers confondus
    QHash<QString, int> load;
    for (const Download &d : std::as_const(m_downloads))
        for (const Request &r : d.inFlight)
            ++load[r.source];
    // Les plus rapides d'abord ; une source trois fois plus lente que la meilleure n'a qu'un morceau en vol
    QStringList peers;
    for (PeerConnection *p : activePeers(Protocol::FilesVersion))
        peers << m_active.key(p);
    std::sort(peers.begin(), peers.end(), [this](const QString &a, const QString &b) {
        return m_chunkMs.value(a, 0) < m_chunkMs.value(b, 0); // inconnue : essayée en priorité
    });
    double best = 0;
    for (const QString &p : std::as_const(peers))
        if (m_chunkMs.contains(p) && (best == 0 || m_chunkMs.value(p) < best))
            best = m_chunkMs.value(p);
    auto capacity = [&](const QString &peer) {
        const bool slow = best > 0 && m_chunkMs.value(peer, 0) > 3 * best;
        return (slow ? 1 : PerSource) - load.value(peer);
    };

    for (auto it = m_downloads.begin(); it != m_downloads.end(); ++it) {
        const QString id = it.key();
        const QBitArray have = m_files->received(id);
        if (have.isEmpty())
            continue;
        QHash<int, int> requested; // morceau -> demandes en vol
        QSet<QString> sources;
        for (const Request &r : std::as_const(it->inFlight)) {
            ++requested[r.chunk];
            sources.insert(r.source);
        }
        const qint64 t = now();
        const auto usable = [&](const QString &p) {
            return !it->bad.contains(p) && it->refusedUntil.value(p, 0) <= t;
        };
        QStringList candidates;
        for (const QString &p : std::as_const(peers))
            if (usable(p))
                candidates << p;
        std::stable_sort(candidates.begin(), candidates.end(), [&](const QString &a, const QString &b) {
            return it->failures.value(a) < it->failures.value(b);
        });
        if (contested(id)) {
            // Une seule source, qui a tout : si elle est honnête, ses morceaux désignent la vraie fiche
            if (!candidates.contains(it->sole)) {
                it->sole.clear();
                for (const QString &p : std::as_const(candidates))
                    if (it->sole.isEmpty() && m_peerFiles.value(p).contains(id) && m_peerFiles.value(p).value(id).isEmpty())
                        it->sole = p;
                it->soleSince = t;
                it->refuted.clear();
            }
            candidates = it->sole.isEmpty() ? QStringList() : QStringList{it->sole};
        }
        // Rareté de chaque morceau manquant : combien de membres connectés l'ont
        QHash<int, int> holders;
        for (int i = 0; i < have.size(); ++i)
            if (!have.testBit(i))
                for (const QString &p : std::as_const(candidates))
                    if (peerHasChunk(p, id, i))
                        ++holders[i];
        bool sent = false;
        for (const QString &peer : std::as_const(candidates)) {
            while (capacity(peer) > 0 && (sources.contains(peer) || sources.size() < MaxSources)) {
                // Le plus rare de ceux qu'il a et que personne n'envoie encore ; à défaut (fin du
                // téléchargement), un morceau déjà demandé à un autre, une seule fois de plus
                int pick = -1, pickHolders = 0, pickRequests = 0;
                for (auto h = holders.cbegin(); h != holders.cend(); ++h) {
                    const int i = h.key(), asked = requested.value(i);
                    if (asked >= 2 || !peerHasChunk(peer, id, i))
                        continue;
                    bool mine = false;
                    for (const Request &r : std::as_const(it->inFlight))
                        mine = mine || (r.source == peer && r.chunk == i);
                    if (mine)
                        continue;
                    const bool better = pick < 0 || asked < pickRequests
                                        || (asked == pickRequests && (h.value() < pickHolders
                                                                      || (h.value() == pickHolders && i < pick)));
                    if (better) {
                        pick = i;
                        pickHolders = h.value();
                        pickRequests = asked;
                    }
                }
                if (pick < 0 || (pickRequests > 0 && requested.size() < holders.size()))
                    break; // rien pour lui, ou il reste des morceaux que personne n'envoie
                m_active.value(peer)->send({{"t", "file-want"}, {"f", id}, {"i", pick}});
                it->inFlight.append({peer, pick, now()});
                ++requested[pick];
                ++load[peer];
                sources.insert(peer);
                sent = true;
            }
        }
        if (sent)
            emit fileChanged(id);
    }
}

void GroupNode::filesTick()
{
    // Morceau demandé resté sans réponse : on le redemande, éventuellement à un autre
    const qint64 t = now();
    bool expired = false;
    for (auto it = m_downloads.begin(); it != m_downloads.end(); ++it) {
        const auto before = it->inFlight.size();
        QSet<QString> silent;
        for (const Request &r : std::as_const(it->inFlight))
            if (t - r.at > m_timing.fileRequestTimeoutMs)
                silent.insert(r.source);
        // Seule source, elle ne retient pas le téléchargement en donnant au compte-gouttes : de plus en plus de temps
        // à chacune, à tour de rôle
        if (!it->sole.isEmpty()
            && t - it->soleSince > (4 * m_timing.fileRequestTimeoutMs << qMin(it->failures.value(it->sole), 5)))
            silent.insert(it->sole);
        for (const QString &p : std::as_const(silent))
            ++it->failures[p];
        if (silent.contains(it->sole)) {
            it->sole.clear();
            it->inFlight.clear();
            expired = true;
        }
        it->inFlight.erase(std::remove_if(it->inFlight.begin(), it->inFlight.end(),
                                          [&](const Request &r) { return t - r.at > m_timing.fileRequestTimeoutMs; }),
                           it->inFlight.end());
        expired = expired || it->inFlight.size() != before;
        for (auto r = it->refusedUntil.begin(); r != it->refusedUntil.end();) {
            expired = expired || *r <= t;
            r = *r <= t ? it->refusedUntil.erase(r) : std::next(r);
        }
    }
    if (expired)
        pumpDownloads();
    if (!m_serveQueue.isEmpty())
        serveQueued();
    if (t - m_lastCleanup > 12LL * 3600 * 1000) { // fichiers de plus de 30 jours
        m_lastCleanup = t;
        m_files->cleanup(t);
    }
}
