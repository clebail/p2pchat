#include "syncengine.h"

#include "crypto.h"
#include "folderfiles.h"
#include "ignorerules.h"
#include "protocol.h"
#include "syncpath.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QtEndian>

namespace FolderSync {

namespace {

const QString UnknownEpoch(2 * EpochBytes, QLatin1Char('0')); // index d'un autre poste, pas encore annoncé

qint64 now()
{
    return QDateTime::currentMSecsSinceEpoch();
}

QByteArray foldersAad()
{
    return QByteArrayLiteral("p2pchat-folders");
}

QByteArray be32(quint32 v)
{
    QByteArray out(4, '\0');
    qToBigEndian(v, out.data());
    return out;
}

quint32 readBe32(const QByteArray &data, int at)
{
    return qFromBigEndian<quint32>(data.constData() + at);
}

// Numéro de demande, tel que reçu (0 : illisible)
quint32 requestId(const QJsonObject &o)
{
    const double r = o.value("r").toDouble();
    return r >= 1 && r <= 4294967295.0 && r == double(quint32(r)) ? quint32(r) : 0;
}

// Chemin reçu : sous sa forme canonique, sinon vide
QString receivedPath(const QJsonObject &o)
{
    const QString p = o.value("p").toString();
    return checkPath(p) == p ? p : QString();
}

QByteArray receivedHash(const QJsonValue &v)
{
    const QByteArray h = QByteArray::fromBase64(v.toString().toLatin1());
    return h.size() == 32 ? h : QByteArray();
}

// Les dossiers ne s'emboîtent pas : un fichier serait à deux dossiers à la fois
bool overlaps(const QString &a, const QString &b)
{
    const QString x = QDir::cleanPath(a) + QLatin1Char('/'), y = QDir::cleanPath(b) + QLatin1Char('/');
    return x.startsWith(y) || y.startsWith(x);
}

} // namespace

Engine::Engine(const QString &dir, const QByteArray &key, Transport &transport, QObject *parent)
    : QObject(parent), m_dir(dir), m_key(key), m_transport(transport)
{
    m_pump.setInterval(100);
    connect(&m_pump, &QTimer::timeout, this, &Engine::pump);
    m_saveRemote.setSingleShot(true);
    m_saveRemote.setInterval(2000);
    connect(&m_saveRemote, &QTimer::timeout, this, &Engine::flushRemote);
    m_pullTimer.setSingleShot(true);
    connect(&m_pullTimer, &QTimer::timeout, this, &Engine::runPulls);
    m_scans.setMaxThreadCount(2);
    m_watchTimer.setSingleShot(true);
    m_watchTimer.setInterval(WatchDelayMs);
    connect(&m_watchTimer, &QTimer::timeout, this, [this] {
        const QSet<QString> ids = m_changed;
        m_changed.clear();
        for (const QString &id : ids)
            rescan(id);
    });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString &path) {
        const QString id = m_watchedBy.value(path);
        if (id.isEmpty())
            return;
        m_changed.insert(id);
        m_watchTimer.start(); // repoussé tant que ça bouge
    });
    m_periodic.setInterval(int(UnwatchedScanMs));
    connect(&m_periodic, &QTimer::timeout, this, &Engine::periodicScans);
    m_periodic.start();
    load();
}

Engine::~Engine()
{
    for (auto &[id, s] : m_folders)
        *s->cancel = true;
    m_scans.waitForDone(); // un parcours en cours s'arrête au fichier suivant
    flushRemote();
}

// ---------------------------------------------------------------- Rangement

QString Engine::folderDir(const QString &folderId) const
{
    return QDir(m_dir).filePath(folderId);
}

QString Engine::remoteFile(const QString &folderId, const QString &device) const
{
    const QByteArray name = QCryptographicHash::hash(device.toUtf8(), QCryptographicHash::Sha256).toHex().left(32);
    return QDir(folderDir(folderId)).filePath(QString::fromLatin1(name) + QStringLiteral(".idx"));
}

void Engine::load()
{
    QFile f(QDir(m_dir).filePath(QStringLiteral("folders.json")));
    if (!f.open(QIODevice::ReadOnly))
        return;
    QByteArray data = f.read(16 * 1024 * 1024);
    // Chiffrée d'abord : une liste chiffrée commence par des octets au hasard, « { » une fois sur 256
    QByteArray plain;
    if (!m_key.isEmpty() && Crypto::open(m_key, data, plain, foldersAad())) {
        data = plain;
    } else if (!data.startsWith('{')) {
        qWarning("[dossiers] liste des dossiers illisible");
        return;
    }
    const QJsonArray list = QJsonDocument::fromJson(data).object().value("folders").toArray();
    for (const QJsonValue &v : list) {
        const auto config = Folder::fromJson(v.toObject());
        if (!config || m_folders.count(config->id) || int(m_folders.size()) >= MaxFolders)
            continue;
        auto s = std::make_unique<FolderState>();
        s->config = *config;
        QString why;
        auto local = Index::load(QDir(folderDir(config->id)).filePath(QStringLiteral("local.idx")), config->id, m_key,
                                 &why);
        if (local && local->device() == m_transport.ownDevice())
            s->local = std::make_unique<Index>(*local);
        else
            s->local = std::make_unique<Index>(config->id, m_transport.ownDevice());
        for (const QString &d : config->devices) {
            auto r = Index::load(remoteFile(config->id, d), config->id, m_key);
            if (r && r->device() == d)
                s->remote[d] = std::make_unique<Index>(*r);
        }
        // Fichiers à moitié reçus avant l'arrêt (seulement dans un dossier monté)
        if (QFileInfo(QDir(config->root).filePath(QLatin1String(MarkerName))).isFile())
            clearTemp(config->root);
        m_folders[config->id] = std::move(s);
    }
}

void Engine::saveFolders() const
{
    QJsonArray list;
    for (const auto &[id, s] : m_folders)
        list.append(s->config.toJson());
    QByteArray data = QJsonDocument(QJsonObject{{"format", 1}, {"folders", list}}).toJson(QJsonDocument::Compact);
    if (!m_key.isEmpty())
        data = Crypto::seal(m_key, data, foldersAad());
    QDir().mkpath(m_dir);
    QSaveFile f(QDir(m_dir).filePath(QStringLiteral("folders.json")));
    if (data.isEmpty() || !f.open(QIODevice::WriteOnly))
        return;
    f.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    f.write(data);
    f.commit();
}

void Engine::saveLocal(const FolderState &s) const
{
    s.local->save(QDir(folderDir(s.config.id)).filePath(QStringLiteral("local.idx")), m_key);
}

void Engine::saveRemoteLater(const QString &folderId, const QString &device)
{
    m_dirtyRemote.insert({folderId, device});
    if (!m_saveRemote.isActive())
        m_saveRemote.start();
}

void Engine::flushRemote()
{
    const auto dirty = m_dirtyRemote;
    m_dirtyRemote.clear();
    for (const auto &[folderId, device] : dirty) {
        const FolderState *s = state(folderId);
        if (!s)
            continue;
        const auto it = s->remote.find(device);
        if (it != s->remote.end())
            it->second->save(remoteFile(folderId, device), m_key);
    }
}

Index &Engine::remote(FolderState &s, const QString &device)
{
    auto &r = s.remote[device];
    if (!r)
        r = std::make_unique<Index>(s.config.id, device, UnknownEpoch);
    return *r;
}

// ---------------------------------------------------------------- Dossiers

Engine::FolderState *Engine::state(const QString &folderId)
{
    const auto it = m_folders.find(folderId);
    return it == m_folders.end() ? nullptr : it->second.get();
}

const Engine::FolderState *Engine::state(const QString &folderId) const
{
    const auto it = m_folders.find(folderId);
    return it == m_folders.end() ? nullptr : it->second.get();
}

bool Engine::shares(const QString &folderId, const QString &device) const
{
    const FolderState *s = state(folderId);
    const auto peer = m_peers.constFind(device);
    return s && s->config.devices.contains(device) && peer != m_peers.cend() && peer->folders.contains(folderId);
}

QList<Folder> Engine::folders() const
{
    QList<Folder> out;
    for (const auto &[id, s] : m_folders)
        out << s->config;
    return out;
}

std::optional<Folder> Engine::folder(const QString &id) const
{
    const FolderState *s = state(id);
    return s ? std::optional<Folder>(s->config) : std::nullopt;
}

QString Engine::addFolder(const QString &root, const QString &label, FolderType type, const QStringList &devices,
                          QString *error)
{
    QString id = Index::newFolderId();
    while (state(id))
        id = Index::newFolderId();
    return createFolder(id, root, label, type, devices, error) ? id : QString();
}

bool Engine::createFolder(const QString &id, const QString &root, const QString &label, FolderType type,
                          const QStringList &devices, QString *error)
{
    const auto fail = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (int(m_folders.size()) >= MaxFolders)
        return fail(Texts::tr("trop de dossiers synchronisés"));
    if (state(id))
        return fail(Texts::tr("ce dossier est déjà synchronisé"));
    const QString clean = QDir::cleanPath(QDir(root).absolutePath());
    for (const auto &[other, s] : m_folders)
        if (overlaps(clean, s->config.root))
            return fail(Texts::tr("ce dossier contient un dossier déjà synchronisé, ou est dans l'un d'eux"));
    QString why;
    if (!Scanner::prepare(clean, &why))
        return fail(why);
    clearTemp(clean);
    auto s = std::make_unique<FolderState>();
    s->config.id = id;
    s->config.label = cleanLabel(label.isEmpty() ? QFileInfo(clean).fileName() : label);
    s->config.root = clean;
    s->config.type = type;
    for (const QString &d : devices)
        if (!d.isEmpty() && d.size() <= MaxDeviceIdLength && d != m_transport.ownDevice() &&
            !s->config.devices.contains(d) && s->config.devices.size() < MaxFolderDevices)
            s->config.devices << d;
    s->local = std::make_unique<Index>(id, m_transport.ownDevice());
    m_folders[id] = std::move(s);
    saveFolders();
    rescan(id);
    emit foldersChanged();
    helloAll();
    return true;
}

bool Engine::acceptOffer(const QString &device, const QString &folderId, const QString &root, FolderType type,
                         QString *error)
{
    const auto offer = std::find_if(m_offers.cbegin(), m_offers.cend(), [&](const Offer &o) {
        return o.device == device && o.folderId == folderId;
    });
    if (offer == m_offers.cend()) {
        if (error)
            *error = Texts::tr("offre introuvable");
        return false;
    }
    if (!createFolder(folderId, root, offer->label, type, {device}, error))
        return false;
    m_offers.erase(std::remove_if(m_offers.begin(), m_offers.end(),
                                  [&](const Offer &o) { return o.folderId == folderId; }),
                   m_offers.end());
    emit offersChanged();
    return true;
}

void Engine::declineOffer(const QString &device, const QString &folderId)
{
    m_declined.insert(device + QLatin1Char('/') + folderId);
    m_offers.erase(std::remove_if(m_offers.begin(), m_offers.end(),
                                  [&](const Offer &o) { return o.device == device && o.folderId == folderId; }),
                   m_offers.end());
    emit offersChanged();
}

QList<Offer> Engine::offers() const
{
    return m_offers;
}

bool Engine::shareWith(const QString &folderId, const QString &device)
{
    FolderState *s = state(folderId);
    if (!s || device.isEmpty() || device.size() > MaxDeviceIdLength || device == m_transport.ownDevice() ||
        s->config.devices.contains(device) || s->config.devices.size() >= MaxFolderDevices)
        return false;
    s->config.devices << device;
    saveFolders();
    emit foldersChanged();
    if (m_peers.contains(device))
        sendHello(device);
    return true;
}

void Engine::removeFolder(const QString &folderId)
{
    FolderState *s = state(folderId);
    if (!s)
        return;
    *s->cancel = true;
    unwatch(*s);
    m_folders.erase(folderId);
    QDir(folderDir(folderId)).removeRecursively(); // les index ; les fichiers du dossier restent
    for (Peer &p : m_peers)
        p.folders.remove(folderId);
    saveFolders();
    emit foldersChanged();
    helloAll();
}

void Engine::setPaused(const QString &folderId, bool paused)
{
    FolderState *s = state(folderId);
    if (!s || s->config.paused == paused)
        return;
    s->config.paused = paused;
    saveFolders();
    emit foldersChanged();
    if (!paused)
        rescan(folderId);
}

void Engine::setType(const QString &folderId, FolderType type)
{
    FolderState *s = state(folderId);
    if (!s || s->config.type == type)
        return;
    s->config.type = type;
    saveFolders();
    emit foldersChanged();
    rescan(folderId); // envoi : nos changements annoncés ; réception : ceux des autres appliqués
}

const Index *Engine::localIndex(const QString &folderId) const
{
    const FolderState *s = state(folderId);
    return s ? s->local.get() : nullptr;
}

const Index *Engine::remoteIndex(const QString &folderId, const QString &device) const
{
    const FolderState *s = state(folderId);
    if (!s)
        return nullptr;
    const auto it = s->remote.find(device);
    return it == s->remote.end() ? nullptr : it->second.get();
}

void Engine::rescan(const QString &folderId)
{
    if (FolderState *s = state(folderId))
        beginScan(*s, true);
}

const ScanResult *Engine::lastScan(const QString &folderId) const
{
    const FolderState *s = state(folderId);
    return s && s->lastScan ? &*s->lastScan : nullptr;
}

// ---------------------------------------------------------------- Connexions

void Engine::onConnected(const QString &device)
{
    if (!m_peers.contains(device)) // son hello a pu arriver juste avant
        m_peers.insert(device, Peer());
    // Une nouvelle source : ce qui n'avait pas pu être récupéré est retenté tout de suite
    for (auto &[id, s] : m_folders)
        if (s->config.devices.contains(device))
            s->problems.clear();
    sendHello(device);
    if (!m_pump.isActive())
        m_pump.start();
}

void Engine::onDisconnected(const QString &device)
{
    m_peers.remove(device);
    const auto pending = m_pending.keys();
    for (const quint32 r : pending)
        if (m_pending.value(r).device == device)
            finish(r, false);
    if (m_peers.isEmpty() && m_pending.isEmpty())
        m_pump.stop();
}

void Engine::sendHello(const QString &device)
{
    QJsonArray list;
    for (const auto &[id, s] : m_folders) {
        if (!s->config.devices.contains(device))
            continue;
        const auto r = s->remote.find(device);
        const Index *known = r == s->remote.end() ? nullptr : r->second.get();
        list.append(QJsonObject{{"id", id},
                                {"n", s->config.label},
                                {"e", s->local->epoch()},
                                {"k", QString::number(known ? known->sequence() : 0)},
                                {"ke", known ? known->epoch() : UnknownEpoch},
                                {"ds", QJsonArray::fromStringList(s->config.devices)}});
    }
    m_transport.send(device, {{"t", "self-fs-hello"}, {"f", list}});
}

void Engine::helloAll()
{
    for (auto it = m_peers.cbegin(); it != m_peers.cend(); ++it)
        sendHello(it.key());
}

void Engine::onMessage(const QString &device, const QJsonObject &message)
{
    const QString type = message.value("t").toString();
    if (type == "self-fs-hello")
        onHello(device, message);
    else if (type == "self-fs-index")
        onIndex(device, message);
    else if (type == "self-fs-hreq")
        onHashRequest(device, message);
    else if (type == "self-fs-breq")
        onBlockRequest(device, message);
    else if (type == "self-fs-no") {
        const quint32 r = requestId(message);
        if (m_pending.contains(r) && m_pending.value(r).device == device)
            finish(r, false);
    }
}

void Engine::onHello(const QString &device, const QJsonObject &message)
{
    auto peer = m_peers.find(device);
    if (peer == m_peers.end()) // arrivé avant onConnected : le Transport ne transmet que d'un poste connecté
        peer = m_peers.insert(device, Peer());
    const QJsonArray list = message.value("f").toArray();
    if (list.size() > MaxFolders)
        return;
    const QString own = m_transport.ownDevice();
    QHash<QString, PeerFolder> announced;
    bool configChanged = false, offersChanged = false;
    for (const QJsonValue &v : list) {
        const QJsonObject o = v.toObject();
        const QString id = o.value("id").toString(), epoch = o.value("e").toString();
        if (!Index::isFolderId(id) || !Index::isEpoch(epoch))
            continue;
        FolderState *s = state(id);
        if (!s) { // une offre
            const bool known = std::any_of(m_offers.cbegin(), m_offers.cend(), [&](const Offer &x) {
                return x.device == device && x.folderId == id;
            });
            if (!known && !m_declined.contains(device + QLatin1Char('/') + id) && m_offers.size() < MaxFolders) {
                m_offers << Offer{device, id, cleanLabel(o.value("n").toString())};
                offersChanged = true;
            }
            continue;
        }
        QStringList &devices = s->config.devices;
        if (!devices.contains(device)) {
            if (!m_transport.mayIntroduce(device) || devices.size() >= MaxFolderDevices)
                continue; // pas partagé avec lui
            devices << device;
            configChanged = true;
        }
        const QJsonArray others = o.value("ds").toArray();
        if (others.size() <= MaxFolderDevices)
            for (const QJsonValue &d : others) {
                const QString other = d.toString();
                if (!other.isEmpty() && other.size() <= MaxDeviceIdLength && other != own && !devices.contains(other) &&
                    devices.size() < MaxFolderDevices && m_transport.mayIntroduce(other)) {
                    devices << other;
                    configChanged = true;
                }
            }
        Index &r = remote(*s, device);
        if (r.epoch() != epoch) { // son index a été recréé (ou nous ne le connaissions pas) : tout reprendre
            r.reset(epoch);
            saveRemoteLater(id, device);
        }
        bool ok = false;
        const quint64 known = o.value("k").toString().toULongLong(&ok);
        PeerFolder pf;
        if (ok && o.value("ke").toString() == s->local->epoch())
            pf.sent = qMin(known, s->local->sequence());
        // Pendant la connexion, ce qu'il connaît ne fait que grandir : ce qui est en route n'est pas renvoyé
        if (peer->folders.contains(id))
            pf.sent = qMax(pf.sent, peer->folders.value(id).sent);
        announced.insert(id, pf);
    }
    // Un dossier qu'il annonce pour la première fois (il vient de l'accepter) : notre hello, pour qu'il connaisse les
    // postes du dossier (le sien ne change rien chez nous, nous ne lui répondrions pas sinon)
    bool newlyShared = false;
    for (auto it = announced.cbegin(); it != announced.cend(); ++it)
        newlyShared |= !peer->folders.contains(it.key());
    peer->folders = announced;
    if (newlyShared && !configChanged)
        sendHello(device);
    if (offersChanged)
        emit this->offersChanged();
    if (configChanged) {
        saveFolders();
        emit foldersChanged();
        helloAll(); // les postes ajoutés doivent savoir que nous partageons ce dossier avec eux
    }
    for (auto it = announced.cbegin(); it != announced.cend(); ++it)
        schedulePull(it.key()); // une source de plus
    pump();
}

void Engine::onIndex(const QString &device, const QJsonObject &message)
{
    const QString id = message.value("f").toString();
    FolderState *s = state(id);
    if (!s || !shares(id, device))
        return;
    Index &r = remote(*s, device);
    if (message.value("e").toString() != r.epoch())
        return; // un lot d'avant que son index soit recréé
    const QJsonArray entries = message.value("x").toArray();
    if (entries.size() > MaxEntriesPerBatch)
        return;
    bool changed = false;
    for (const QJsonValue &v : entries) {
        const auto e = FileEntry::fromJson(v.toObject());
        if (!e)
            continue;
        if (!r.recordRemote(*e))
            break; // plein
        changed = true;
    }
    if (changed) {
        saveRemoteLater(id, device);
        emit remoteIndexChanged(id, device);
        schedulePull(id);
    }
}

// ---------------------------------------------------------------- Demandes reçues

void Engine::refuse(const QString &device, const QJsonValue &request)
{
    m_transport.send(device, {{"t", "self-fs-no"}, {"r", request}});
}

void Engine::onHashRequest(const QString &device, const QJsonObject &message)
{
    const quint32 r = requestId(message);
    if (!r)
        return;
    const QString id = message.value("f").toString(), path = receivedPath(message);
    const QByteArray blocksHash = receivedHash(message.value("h"));
    const double at = message.value("at").toDouble(-1);
    const FolderState *s = state(id);
    const FileEntry *e = s && shares(id, device) && !path.isEmpty() ? s->local->entry(path) : nullptr;
    if (!e || e->deleted || blocksHash.isEmpty() || e->blocksHash != blocksHash || at < 0 ||
        at >= double(e->blocks.size()) || at != double(int(at)) || e->blocks.size() != FileEntry::blockCount(e->size)) {
        refuse(device, message.value("r"));
        return;
    }
    const int from = int(at), n = qMin(m_hashesPerFrame, int(e->blocks.size()) - from);
    QByteArray payload = be32(r) + be32(quint32(from)) + be32(quint32(e->blocks.size()));
    for (int i = from; i < from + n; ++i)
        payload += e->blocks.at(i);
    m_transport.sendBinary(device, Protocol::FolderHashesFrame, payload);
}

void Engine::onBlockRequest(const QString &device, const QJsonObject &message)
{
    const auto peer = m_peers.find(device);
    if (peer == m_peers.end() || !requestId(message))
        return;
    if (peer->queue.size() >= MaxQueuedRequests) {
        refuse(device, message.value("r"));
        return;
    }
    if (!peer->queue.isEmpty() || !serveBlock(device, message))
        peer->queue << message;
}

bool Engine::serveBlock(const QString &device, const QJsonObject &message)
{
    const quint32 r = requestId(message);
    const QString id = message.value("f").toString(), path = receivedPath(message);
    const QByteArray hash = receivedHash(message.value("b"));
    const double index = message.value("i").toDouble(-1);
    const FolderState *s = state(id);
    const FileEntry *e = s && shares(id, device) && !path.isEmpty() ? s->local->entry(path) : nullptr;
    if (!e || e->deleted || hash.isEmpty() || index < 0 || index >= double(e->blocks.size()) ||
        index != double(int(index)) || e->blocks.at(int(index)) != hash) {
        refuse(device, message.value("r"));
        return true;
    }
    if (m_transport.pendingBytes(device) >= SendWindowBytes)
        return false;
    // Seulement dans le dossier, jamais au travers d'un lien (un dossier remplacé par un lien depuis le parcours)
    const QString full = QDir(s->config.root).filePath(path);
    const QFileInfo info(full);
    const QString canonicalRoot = QFileInfo(s->config.root).canonicalFilePath();
    const QString expected = QDir(canonicalRoot).filePath(path).normalized(QString::NormalizationForm_C);
    QFile f(full);
    QByteArray data;
    if (info.isFile() && !canonicalRoot.isEmpty() &&
        info.canonicalFilePath().normalized(QString::NormalizationForm_C) == expected && f.open(QIODevice::ReadOnly) &&
        f.seek(qint64(index) * BlockBytes))
        data = f.read(BlockBytes);
    if (data.isEmpty() || QCryptographicHash::hash(data, QCryptographicHash::Sha256) != hash) {
        refuse(device, message.value("r")); // changé sur le disque depuis le parcours
        return true;
    }
    m_transport.sendBinary(device, Protocol::FolderBlockFrame, be32(r) + data);
    return true;
}

// ---------------------------------------------------------------- Nos demandes

void Engine::requestHashes(const QString &device, const QString &folderId, const QString &path,
                           const QByteArray &blocksHash, int count, HashesDone done)
{
    if (count == 0) { // fichier vide : rien à demander
        const bool ok = FileEntry::hashOf({}) == blocksHash;
        QMetaObject::invokeMethod(this, [done, ok] { done(ok, {}); }, Qt::QueuedConnection);
        return;
    }
    if (!m_peers.contains(device) || count < 0 || count > FileEntry::blockCount(MaxFileBytes)) {
        QMetaObject::invokeMethod(this, [done] { done(false, {}); }, Qt::QueuedConnection);
        return;
    }
    const quint32 r = m_nextRequest++;
    Pending p;
    p.device = device;
    p.deadline = now() + RequestTimeoutMs;
    p.folderId = folderId;
    p.path = path;
    p.blocksHash = blocksHash;
    p.count = count;
    p.hashesDone = std::move(done);
    m_pending.insert(r, p);
    m_transport.send(device, {{"t", "self-fs-hreq"},
                              {"f", folderId},
                              {"p", path},
                              {"h", QString::fromLatin1(blocksHash.toBase64())},
                              {"at", 0},
                              {"r", double(r)}});
    if (!m_pump.isActive())
        m_pump.start();
}

void Engine::requestBlock(const QString &device, const QString &folderId, const QString &path, int index,
                          const QByteArray &hash, BlockDone done)
{
    if (!m_peers.contains(device)) {
        QMetaObject::invokeMethod(this, [done] { done(false, {}); }, Qt::QueuedConnection);
        return;
    }
    const quint32 r = m_nextRequest++;
    Pending p;
    p.device = device;
    p.deadline = now() + RequestTimeoutMs;
    p.blockHash = hash;
    p.blockDone = std::move(done);
    m_pending.insert(r, p);
    m_transport.send(device, {{"t", "self-fs-breq"},
                              {"f", folderId},
                              {"p", path},
                              {"i", index},
                              {"b", QString::fromLatin1(hash.toBase64())},
                              {"r", double(r)}});
    if (!m_pump.isActive())
        m_pump.start();
}

void Engine::onBinary(const QString &device, quint8 type, const QByteArray &payload)
{
    if (payload.size() < 4)
        return;
    const quint32 r = readBe32(payload, 0);
    const auto it = m_pending.find(r);
    if (it == m_pending.end() || it->device != device)
        return; // pas demandé à ce poste
    if (type == Protocol::FolderBlockFrame && it->blockDone) {
        const QByteArray data = payload.mid(4);
        const bool ok = !data.isEmpty() && data.size() <= BlockBytes &&
                        QCryptographicHash::hash(data, QCryptographicHash::Sha256) == it->blockHash;
        finish(r, ok, ok ? data : QByteArray());
    } else if (type == Protocol::FolderHashesFrame && it->hashesDone) {
        if (payload.size() < 12 || (payload.size() - 12) % 32 != 0) {
            finish(r, false);
            return;
        }
        const quint32 at = readBe32(payload, 4), total = readBe32(payload, 8);
        const int n = (payload.size() - 12) / 32;
        if (at != quint32(it->hashes.size()) || total != quint32(it->count) || n == 0 || at + quint32(n) > total) {
            finish(r, false);
            return;
        }
        for (int i = 0; i < n; ++i)
            it->hashes << payload.mid(12 + 32 * i, 32);
        if (it->hashes.size() < it->count) { // la suite
            it->deadline = now() + RequestTimeoutMs;
            m_transport.send(device, {{"t", "self-fs-hreq"},
                                      {"f", it->folderId},
                                      {"p", it->path},
                                      {"h", QString::fromLatin1(it->blocksHash.toBase64())},
                                      {"at", int(it->hashes.size())},
                                      {"r", double(r)}});
            return;
        }
        finish(r, FileEntry::hashOf(it->hashes) == it->blocksHash);
    }
}

void Engine::finish(quint32 request, bool ok, const QByteArray &data)
{
    const auto it = m_pending.find(request);
    if (it == m_pending.end())
        return;
    const Pending p = it.value();
    m_pending.erase(it);
    if (p.hashesDone)
        p.hashesDone(ok, ok ? p.hashes : QList<QByteArray>());
    else if (p.blockDone)
        p.blockDone(ok, data);
}

// ---------------------------------------------------------------- Envois au rythme des connexions

void Engine::pump()
{
    const qint64 t = now();
    const auto pending = m_pending.keys();
    for (const quint32 r : pending)
        if (m_pending.contains(r) && m_pending.value(r).deadline < t)
            finish(r, false);

    for (auto peer = m_peers.begin(); peer != m_peers.end(); ++peer) {
        const QString device = peer.key();
        // Lots d'index
        for (auto f = peer->folders.begin(); f != peer->folders.end(); ++f) {
            const FolderState *s = state(f.key());
            if (!s || !s->config.devices.contains(device))
                continue;
            while (s->local->sequence() > f->sent && m_transport.pendingBytes(device) < SendWindowBytes) {
                QJsonArray batch;
                qint64 bytes = 0;
                quint64 last = f->sent;
                for (const FileEntry &e : s->local->since(f->sent, MaxEntriesPerBatch)) {
                    const QJsonObject o = e.toJson(false);
                    bytes += QJsonDocument(o).toJson(QJsonDocument::Compact).size() + 1;
                    if (!batch.isEmpty() && bytes > BatchBytes)
                        break;
                    batch.append(o);
                    last = e.sequence;
                }
                if (batch.isEmpty())
                    break;
                m_transport.send(device, {{"t", "self-fs-index"}, {"f", f.key()}, {"e", s->local->epoch()}, {"x", batch}});
                f->sent = last;
            }
        }
        // Morceaux en attente
        while (!peer->queue.isEmpty() && serveBlock(device, peer->queue.constFirst()))
            peer->queue.removeFirst();
    }
    if (m_peers.isEmpty() && m_pending.isEmpty())
        m_pump.stop();
}

} // namespace FolderSync
