#include "groupnode.h"
#include "groupnode_p.h"

#include "crypto.h"
#include "gamerecord.h"
#include "invitation.h"
#include "peerconnection.h"
#include "switchboard.h"
#include "vault.h"

#include <QDebug>
#include <QFile>
#include <QJsonDocument>
#include <QFileInfo>
#include <QSaveFile>
#include <QTcpSocket>

#include <algorithm>

using GroupNodePrivate::now;
using Protocol::isValidOnion;

namespace {

constexpr int MaxSeenIds = 5000;
constexpr int MaxPending = 16; // connexions entrantes pas encore authentifiées

} // namespace

GroupNode::GroupNode(GroupStore &group, const QString &historyPath, const Timing &timing, QObject *parent)
    : QObject(parent), m_group(group), m_historyPath(historyPath), m_timing(timing)
{
    // Tentative périodique vers les membres hors ligne (chacun selon son délai, cf. m_backoff)
    m_retryTimer.setInterval(m_timing.retryIntervalMs);
    connect(&m_retryTimer, &QTimer::timeout, this, &GroupNode::connectToMembers);
    m_syncTimer.setInterval(m_timing.syncIntervalMs);
    connect(&m_syncTimer, &QTimer::timeout, this, [this] {
        sendInventories(activePeers());
    });
    m_syncTimer.start();

    m_presenceTimer.setSingleShot(true);
    m_presenceTimer.setInterval(m_timing.presenceBatchMs);
    connect(&m_presenceTimer, &QTimer::timeout, this, [this] { broadcast(presenceMessage()); });

    m_typingTimer.setInterval(1000);
    connect(&m_typingTimer, &QTimer::timeout, this, [this] {
        const qint64 t = now();
        for (auto it = m_typing.begin(); it != m_typing.end();)
            it = it.value() <= t ? m_typing.erase(it) : std::next(it);
        if (m_typing.isEmpty())
            m_typingTimer.stop();
        emit typingChanged();
    });

    // Les minuteurs sont suspendus pendant la veille : un tic très en retard signale le réveil
    m_wakeTimer.setInterval(m_timing.wakeTickMs);
    connect(&m_wakeTimer, &QTimer::timeout, this, [this] {
        const qint64 t = now();
        const qint64 gap = t - m_lastTick;
        m_lastTick = t;
        if (gap > m_timing.wakeGapMs)
            onWake(gap);
    });
    m_lastTick = now();
    m_wakeTimer.start();

    for (const QJsonObject &r : m_group.governanceRecords()) // déjà vérifiés lors de leur arrivée
        if (const auto parsed = Governance::parse(r))
            m_chain << *parsed;

    setFilesDir(QFileInfo(historyPath).absolutePath() + "/fichiers");
    m_fileTimer.setInterval(m_timing.fileTickMs);
    connect(&m_fileTimer, &QTimer::timeout, this, &GroupNode::filesTick);
    m_fileTimer.start();
}

GroupNode::~GroupNode()
{
    // Les connexions sont nos enfants : pas de signal closed vers un objet à moitié détruit
    const QList<PeerConnection *> all = m_active.values() + m_attempts.values() + m_pending + m_checks.values();
    for (PeerConnection *c : all)
        c->disconnect(this);
}

bool GroupNode::listen(QString *error)
{
    if (!m_ownBoard) {
        m_ownBoard = new Switchboard(this);
        m_ownBoard->add(this);
    }
    return m_ownBoard->listen(error);
}

quint16 GroupNode::port() const
{
    return m_ownBoard ? m_ownBoard->port() : 0;
}

bool GroupNode::acceptsIncoming() const
{
    return m_group.inGroup() && !m_ownOnion.isEmpty();
}

QList<QByteArray> GroupNode::acceptedSecrets() const
{
    return m_group.acceptedSecrets(now());
}

void GroupNode::setOnline(const QString &ownOnion)
{
    m_ownOnion = ownOnion;
    m_group.noteBound(ownOnion, now()); // les nôtres sont liés à leur conversation (cf. boundHere)
    ensureGenesis(); // groupe créé avant que le réseau soit prêt
    // Juste après le démarrage, Tor peut encore compléter ses informations d'annuaire
    m_backoff.clear();
    m_fastRetryUntil = now() + m_timing.fastRetryMs;
    QTimer::singleShot(m_timing.firstDialDelayMs, this, &GroupNode::connectToMembers);
    m_retryTimer.start();
    emit stateChanged();
}

void GroupNode::setOffline()
{
    m_ownOnion.clear();
    m_retryTimer.stop();
    closeAll();
    emit stateChanged();
}

bool GroupNode::canSend() const
{
    return m_group.inGroup() && !m_group.members().isEmpty() && !m_ownOnion.isEmpty();
}

// ---------------------------------------------------------------- Membres et signatures

bool GroupNode::mergeMember(const QString &onion, const QString &nick)
{
    return m_group.mergeMember(onion, nick, m_ownOnion);
}

bool GroupNode::pinKey(const QString &onion, const QByteArray &key, bool confirmed)
{
    if (!confirmed && key.size() == 32 && isValidOnion(onion) && m_group.pinnedKey(onion).isEmpty()) {
        QSet<QString> keep{onion};
        for (const Member &m : m_group.members())
            keep.insert(m.onion);
        for (const Governance::Record &r : std::as_const(m_chain))
            keep.insert(r.author);
        if (!m_group.makeRoomForProposedKey(keep))
            return false;
    }
    const GroupStore::Pin pin = m_group.pinKey(onion, key, now(), confirmed);
    if (pin == GroupStore::Pin::Replaced) {
        qWarning().noquote() << "[identité] clé annoncée fausse, remplacée pour" << onion.left(8);
        emit keyReplaced(onion, m_group.nickOf(onion));
    }
    return pin != GroupStore::Pin::Refused;
}

QByteArray GroupNode::authorKey(const QJsonObject &record, bool mine) const
{
    // « mine » plutôt que notre adresse : au chargement de l'historique, Tor n'a pas encore démarré
    return mine ? m_group.identityKey() : m_group.pinnedKey(record.value("a").toString());
}

bool GroupNode::boundHere(const QJsonObject &record) const
{
    const bool mine = !m_ownOnion.isEmpty() && record.value("a").toString() == m_ownOnion;
    const QByteArray key = authorKey(record, mine);
    if (!Protocol::Message::isIntact(record, key))
        return false;
    const QString g = groupId();
    if (g.isEmpty())
        return true; // conversation sans gouvernance (version précédente) : rien à quoi se lier
    switch (Protocol::Message::groupBinding(record, key, g)) {
    case Protocol::Message::Binding::Bound:
        return true;
    case Protocol::Message::Binding::Foreign:
        return false;
    case Protocol::Message::Binding::Missing:
        if (Protocol::Message::hasContentId(record))
            return false; // "sg" retiré (ou écrit avant que cette conversation n'ait une gouvernance)
        break;
    }
    // La date fait partie de la signature "s" : un message récent dont on a retiré "sg" reste refusé
    const qint64 since = m_group.boundSince(record.value("a").toString());
    return since == 0 || Protocol::Message::timestamp(record) < since;
}

void GroupNode::bind(QJsonObject &record) const
{
    // Tout juste entré, la gouvernance n'est pas encore arrivée : l'identifiant annoncé par le code d'invitation
    // (contre lequel la chaîne sera vérifiée) lie déjà nos premiers messages, que les autres refuseraient sans lui
    Protocol::Message::bindToGroup(record, m_group.identitySeed(), bindingId());
}

QString GroupNode::bindingId() const
{
    const QString g = groupId();
    return g.isEmpty() ? m_group.expectedGroupId() : g;
}

GroupNode::Trust GroupNode::verify(const QJsonObject &msg, bool mine) const
{
    if (!msg.contains("s"))
        return Trust::Unsigned;
    return Protocol::Message::verify(msg, authorKey(msg, mine)) ? Trust::Verified : Trust::Invalid;
}

QString GroupNode::verifiedReplyTo(const QJsonObject &msg, bool mine) const
{
    return Protocol::Message::verifiedReplyTo(msg, authorKey(msg, mine));
}

QByteArray GroupNode::verifiedImage(const QJsonObject &msg, bool mine) const
{
    return Protocol::Message::verifiedImage(msg, authorKey(msg, mine));
}

QJsonObject GroupNode::membersMessage() const
{
    using Protocol::toB64;
    QJsonArray arr;
    arr.append(QJsonObject{{"o", m_ownOnion}, {"n", m_group.nickname()}, {"k", toB64(m_group.identityKey())}});
    for (const Member &m : m_group.members())
        arr.append(QJsonObject{{"o", m.onion}, {"n", m.nick}, {"k", toB64(m_group.pinnedKey(m.onion))}});
    return {{"t", "members"}, {"m", arr}};
}

void GroupNode::createGroup()
{
    if (!m_group.inGroup()) {
        m_group.setSecret(Crypto::randomBytes(16));
        m_group.setFounder(true);
        m_chain.clear();
    }
    ensureGenesis();
    emit stateChanged();
}

GroupNode::JoinResult GroupNode::join(const Invitation &inv)
{
    if (inv.onion == m_ownOnion)
        return JoinResult::OwnCode;
    const bool otherGroup = m_group.inGroup() && !m_group.acceptedSecrets(now()).contains(inv.secret);
    if (const QByteArray known = m_group.pinnedKey(inv.onion); !known.isEmpty() && known != inv.identityKey)
        return JoinResult::KeyMismatch; // vérifié avant de quitter quoi que ce soit
    if (otherGroup) { // autre groupe : quitté (membres, secrets, gouvernance)
        closeAll();
        m_group.leaveGroup();
        m_chain.clear();
    }
    if (!pinKey(inv.onion, inv.identityKey, true)) // code reçu par un canal de confiance
        return JoinResult::KeyMismatch;
    if (!m_group.inGroup() || otherGroup) {
        m_group.setSecret(inv.secret);
        m_group.setExpectedGroupId(inv.groupId);
    }
    m_group.setDeparted(inv.onion, false);
    mergeMember(inv.onion, inv.nickname);
    connectToMembers();
    emit stateChanged();
    return JoinResult::Joined;
}

void GroupNode::leaveGroup()
{
    // Départ annoncé (signé : personne ne peut le faire à notre place) aux membres connectés
    if (!m_ownOnion.isEmpty()) {
        const QJsonObject leave = Governance::createLeave(m_group.identitySeed(), m_ownOnion, bindingId(), now());
        const QList<PeerConnection *> told = activePeers(Governance::Version, nullptr);
        qInfo().noquote() << "[groupe]" << m_ownOnion.left(8) << "départ annoncé à" << told.size() << "membre(s)";
        broadcast(leave, nullptr, Governance::Version);
        // Et à ceux dont la connexion aboutit : déjà prête de leur côté, elle leur ferait croire que nous sommes là
        const QList<PeerConnection *> connecting = m_attempts.values() + m_pending;
        for (PeerConnection *c : connecting)
            c->sendBeforeReady(leave);
    }
    closeAll();
    m_group.leaveGroup();
    m_chain.clear();
    m_lastError.clear();
    emit stateChanged();
}

void GroupNode::announceNickname()
{
    broadcast(membersMessage()); // les autres mettent à jour notre pseudo
}

// ---------------------------------------------------------------- Historique

// Clé de l'historique : vide si le coffre n'est pas ouvert (historique en clair)
static QByteArray historyKey()
{
    const Vault *vault = Vault::current();
    return vault ? vault->key("history") : QByteArray();
}

void GroupNode::loadHistory()
{
    QFile file(m_historyPath);
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QByteArray contents = file.readAll();
    file.close();
    const QByteArray key = historyKey();
    int unreadable = 0;
    const QList<History::Row> rows = History::parse(contents, m_group.clearedBefore(), key, &unreadable);
    if (unreadable > 0)
        qWarning("GroupNode : %d ligne(s) de l'historique illisible(s) (coffre fermé ou autre clé)", unreadable);
    // Lignes encore en clair (avant le coffre) : chiffrées une fois pour toutes
    const QByteArray sealed = History::sealContents(contents, key);
    if (!sealed.isEmpty()) {
        QSaveFile out(m_historyPath);
        if (out.open(QIODevice::WriteOnly) && out.write(sealed) == sealed.size() && out.commit())
            QFile::setPermissions(m_historyPath, QFile::ReadOwner | QFile::WriteOwner);
    }
    const qsizetype firstShown = qMax<qsizetype>(0, rows.size() - History::DisplayedRows);
    const qint64 loadedAt = now();
    for (qsizetype i = 0; i < rows.size(); ++i) {
        const History::Row &row = rows[i];
        if (!row.legacy && !Protocol::Message::wellFormed(row.msg, loadedAt))
            continue; // reçu avant ce contrôle : ni affiché, ni resynchronisé
        if (Reactions::isReaction(row.msg)) {
            if (verifyReaction(row.msg, row.mine))
                acceptReaction(row.msg, row.mine, false);
            continue;
        }
        if (Edits::isEdit(row.msg)) {
            if (Edits::verify(row.msg, authorKey(row.msg, row.mine)))
                acceptEdit(row.msg, row.mine, false);
            continue;
        }
        if (Apps::isGame(row.msg)) {
            if (Apps::verify(row.msg, authorKey(row.msg, row.mine)))
                acceptGameRecord(row.msg, row.mine, false);
            continue;
        }
        const Trust trust = row.legacy ? Trust::Unsigned : verify(row.msg, row.mine);
        if (i >= firstShown) {
            addMessage(row.msg, row.mine, trust, false);
        } else if (trust == Trust::Verified && !Protocol::Message::id(row.msg).isEmpty()) {
            // Les plus anciens (non affichés) restent disponibles pour la synchronisation
            m_store.insert(Protocol::Message::id(row.msg), History::stored(row.msg, row.mine));
            countRecord(row.msg, row.mine, true);
            noteFileAnnounce(row.msg, row.mine);
        }
    }
}

void GroupNode::clearHistory()
{
    QFile::remove(m_historyPath);
    m_store.clear();
    m_reactions.clear();
    m_edits.clear();
    m_games.clear();
    m_gamesByGame.clear();
    m_gameRecent.clear();
    m_gameRecentAll.clear();
    m_gameRevisions.clear();
    m_gamesClearedAt = ++m_gamesRevision;
    m_files->clear(); // fichiers reçus et envoyés : effacés avec la conversation
    m_fileInfos.clear();
    m_sheets.clear();
    m_falseSheets.clear();
    m_usage.clear();
    m_autoFiles.clear();
    m_notAutomatic.clear();
    m_limited.clear();
    m_downloads.clear();
    m_group.setClearedBefore(now());
    emit historyCleared();
}

bool GroupNode::isMine(const QString &id) const
{
    return m_store.value(id).value("mine").toBool();
}

bool GroupNode::isFromMe(const QString &id) const
{
    const QJsonObject m = m_store.value(id);
    return m.value("mine").toBool() || m_group.isMyDevice(m.value("a").toString());
}

QList<Reactions::Summary> GroupNode::reactionSummary(const QString &id) const
{
    return id.isEmpty() ? QList<Reactions::Summary>() : m_reactions.summary(id);
}

void GroupNode::Usage::add(qint64 ts, qint64 size)
{
    items.append({ts, size});
    bytes += size;
}

void GroupNode::Usage::dropBefore(qint64 cutoff)
{
    const auto old = std::remove_if(items.begin(), items.end(), [&](const QPair<qint64, qint64> &i) {
        if (i.first >= cutoff)
            return false;
        bytes -= i.second;
        return true;
    });
    items.erase(old, items.end());
}

static qint64 recordSize(const QJsonObject &record)
{
    return QJsonDocument(record).toJson(QJsonDocument::Compact).size();
}

QString GroupNode::limitedAs(const QString &author) const
{
    return m_group.isKeyConfirmed(author) || m_group.isVerified(author) ? author : QString();
}

bool GroupNode::withinLimits(const QJsonObject &record)
{
    if (m_group.isMyDevice(record.value("a").toString()))
        return true;
    const QString author = limitedAs(record.value("a").toString());
    Usage &usage = m_usage[author];
    const auto room = [&] {
        return usage.items.size() < m_limits.records && usage.bytes + recordSize(record) <= m_limits.bytes;
    };
    if (room())
        return true;
    usage.dropBefore(syncCutoff()); // seulement à la limite atteinte
    if (room())
        return true;
    if (!m_limited.contains(author)) {
        m_limited.insert(author);
        emit sendingLimited(author, m_group.nickOf(author));
    }
    return false;
}

void GroupNode::countRecord(const QJsonObject &record, bool mine, bool loaded)
{
    const qint64 ts = Protocol::Message::timestamp(record);
    const bool old = ts < syncCutoff();
    if (mine || (loaded && old))
        return;
    // Reçu à l'instant avec une date plus vieille que la fenêtre (c'est l'auteur qui la déclare) : compté aujourd'hui,
    // sinon il échapperait à la limite
    m_usage[limitedAs(record.value("a").toString())].add(old ? now() : ts, recordSize(record));
}

void GroupNode::addMessage(const QJsonObject &msg, bool mine, Trust trust, bool save)
{
    const QString id = Protocol::Message::id(msg);
    if (!id.isEmpty() && trust == Trust::Verified) { // seuls les messages authentiques sont resynchronisés
        m_store.insert(id, History::stored(msg, mine));
        m_seenIds.insert(id);
        countRecord(msg, mine, !save);
        noteFileAnnounce(msg, mine);
    }
    emit messageAdded(msg, mine, trust);
    if (save)
        appendToHistoryFile(msg, mine);
}

void GroupNode::appendToHistoryFile(const QJsonObject &record, bool mine)
{
    // Enregistré tel qu'il a été signé : l'historique reste vérifiable
    QFile file(m_historyPath);
    const bool created = !file.exists();
    if (file.open(QIODevice::Append)) {
        if (created)
            file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        file.write(History::toLine(record, mine, historyKey()));
    }
}

// ---------------------------------------------------------------- Envoi

QJsonObject GroupNode::sendMessage(const QString &text, const Protocol::Message::Extras &extras)
{
    if ((text.isEmpty() && extras.image.isEmpty() && extras.file.isEmpty()) || !canSend()
        || text.size() > Protocol::MaxTextLength)
        return {};
    QJsonObject msg = Protocol::Message::create(m_group.identitySeed(), m_ownOnion, m_group.nickname(), text, now(),
                                                extras);
    bind(msg);
    m_seenIds.insert(Protocol::Message::id(msg));
    m_lastTypingSent = 0; // prochaine frappe : signalée tout de suite
    broadcast(msg);       // sans personne en ligne, il partira à la prochaine synchronisation
    addMessage(msg, true, Trust::Verified, true);
    return msg;
}

void GroupNode::typing()
{
    const qint64 t = now();
    if (t - m_lastTypingSent < m_timing.typingSendMs)
        return;
    m_lastTypingSent = t;
    // Seulement aux membres reliés directement : ni signé, ni relayé, ni conservé
    broadcast({{"t", "typing"}});
}

void GroupNode::sendTo(const QString &onion, const QJsonObject &obj)
{
    if (PeerConnection *c = m_active.value(onion))
        c->send(obj);
}

void GroupNode::sendBinaryTo(const QString &onion, quint8 type, const QByteArray &payload)
{
    if (PeerConnection *c = m_active.value(onion))
        c->sendBinary(type, payload);
}

int GroupNode::peerVersion(const QString &onion) const
{
    const PeerConnection *c = m_active.value(onion);
    return c ? c->peerVersion() : 0;
}

qint64 GroupNode::pendingBytes(const QString &onion) const
{
    const PeerConnection *c = m_active.value(onion);
    return c ? c->pendingBytes() : 0;
}

QStringList GroupNode::typingMembers() const
{
    return m_typing.keys();
}

// ---------------------------------------------------------------- Connexions

PeerConnection *GroupNode::newConnection(QTcpSocket *socket, bool outgoing)
{
    auto *c = new PeerConnection(socket, outgoing, m_group.secret(), m_group.nickname(), m_ownOnion,
                                 m_group.identitySeed(), this);
    c->setSecrets(m_group.acceptedSecrets(now())); // actuel, puis précédents (membres absents)
    wire(c);
    return c;
}

void GroupNode::wire(PeerConnection *c)
{
    c->setAdvertisedVersion(m_advertisedVersion);
    connect(c, &PeerConnection::ready, this, [this, c] { setActive(c); });
    connect(c, &PeerConnection::received, this, [this, c](const QJsonObject &o) { onReceived(c, o); });
    connect(c, &PeerConnection::binaryReceived, this,
            [this, c](quint8 type, const QByteArray &payload) { onBinary(c, type, payload); });
    connect(c, &PeerConnection::closed, this, [this, c](const QString &reason) { onClosed(c, reason); });
}

PeerConnection *GroupNode::createIncoming(QTcpSocket *socket, QObject *parent)
{
    return new PeerConnection(socket, false, m_group.secret(), m_group.nickname(), m_ownOnion,
                              m_group.identitySeed(), parent);
}

void GroupNode::adoptIncoming(PeerConnection *c)
{
    if (!acceptsIncoming()) {
        c->close();
        c->deleteLater();
        return;
    }
    // Borne atteinte : la plus ancienne cède sa place (cf. Switchboard) ; onClosed la supprime
    while (m_pending.size() >= MaxPending)
        m_pending.takeFirst()->close();
    c->setParent(this);
    c->setNickname(m_group.nickname());
    wire(c);
    m_pending << c;
}

void GroupNode::connectToMembers()
{
    if (m_ownOnion.isEmpty() || !m_group.inGroup() || !m_dialer)
        return;
    const qint64 t = now();
    for (const Member &m : m_group.members())
        if (!m_active.contains(m.onion) && !m_attempts.contains(m.onion) && m_backoff.value(m.onion).due(t))
            dial(m.onion);
    emit stateChanged();
}

void GroupNode::reconnectNow()
{
    // Les tentatives en cours peuvent rester bloquées jusqu'au délai de poignée de main (45 s)
    const QList<PeerConnection *> stuck = m_attempts.values();
    for (PeerConnection *c : stuck)
        c->close(); // retire la tentative de m_attempts (signal closed synchrone)
    m_backoff.clear();
    m_retryTimer.start(); // repart pour un cycle complet
    connectToMembers();
}

void GroupNode::retrySoon()
{
    if (m_ownOnion.isEmpty())
        return; // réseau pas prêt : setOnline rappellera tout le monde
    m_fastRetryUntil = now() + m_timing.fastRetryMs;
    reconnectNow();
}

void GroupNode::onWake(qint64 gapMs)
{
    qInfo().noquote() << "[réseau] reprise après une pause de" << gapMs / 1000 << "s";
    if (m_ownOnion.isEmpty())
        return;
    // Pendant la pause, nos pings ne sont pas partis : les correspondants nous ont fermé la porte,
    // mais on ne s'en apercevrait qu'au bout du délai d'inactivité. On repart tout de suite.
    if (gapMs > m_timing.sleepKillsLinksMs) {
        const QList<PeerConnection *> dead = m_active.values();
        for (PeerConnection *c : dead)
            c->close();
    }
    retrySoon();
}

void GroupNode::dial(const QString &onion)
{
    QTcpSocket *s = m_dialer(onion);
    if (!s)
        return;
    m_attempts.insert(onion, newConnection(s, true));
}

void GroupNode::confirmByCallback(const QString &onion)
{
    if (m_group.isKeyConfirmed(onion))
        return;
    QTimer::singleShot(m_timing.redialDelayMs, this, [this, onion] {
        // Toujours là : sinon, le rappel habituel s'en charge
        if (!m_dialer || !m_active.contains(onion) || m_checks.contains(onion) || m_group.isKeyConfirmed(onion))
            return;
        QTcpSocket *socket = m_dialer(onion);
        if (!socket)
            return;
        auto *c = new PeerConnection(socket, true, m_group.secret(), m_group.nickname(), m_ownOnion,
                                     m_group.identitySeed(), this);
        c->setSecrets(m_group.acceptedSecrets(now()));
        c->setIdentityCheck();
        m_checks.insert(onion, c);
        connect(c, &PeerConnection::closed, this, [this, c, onion] {
            m_checks.remove(onion);
            c->deleteLater();
        });
        connect(c, &PeerConnection::ready, this, [this, c, onion] {
            const QByteArray key = c->peerIdentityKey();
            const bool genuine = c->peerOnion() == onion;
            c->close();
            if (!genuine || !pinKey(onion, key, true))
                return;
            // Celui qui s'est connecté sous cette adresse n'avait pas la bonne clé : un imposteur
            if (PeerConnection *active = m_active.value(onion); active && active->peerIdentityKey() != key)
                active->close();
        });
    });
}

bool GroupNode::replaceUnseenMember(const QString &onion, const QString &nick)
{
    QList<Member> members = m_group.members();
    if (members.size() < GroupStore::MaxMembers || m_group.isMember(onion))
        return false;
    for (qsizetype i = members.size() - 1; i >= 0; --i) { // les derniers présentés d'abord
        const QString other = members[i].onion;
        if (m_group.isKeyConfirmed(other) || m_seen.contains(other) || m_group.isMyDevice(other) || isAdmin(other))
            continue;
        members.removeAt(i);
        m_group.setMembers(members);
        return mergeMember(onion, nick);
    }
    return false;
}

void GroupNode::onClosed(PeerConnection *c, const QString &reason)
{
    c->deleteLater();
    m_pending.removeOne(c);
    m_sentAt.remove(c);
    m_inventoryAt.remove(c);
    const QString attemptKey = m_attempts.key(c);
    if (!attemptKey.isEmpty()) {
        m_attempts.remove(attemptKey);
        m_lastError.insert(attemptKey, reason);
        const qint64 t = now();
        m_backoff[attemptKey].failed(t, t < m_fastRetryUntil);
    }
    const QString activeKey = m_active.key(c);
    if (!activeKey.isEmpty()) {
        m_active.remove(activeKey);
        m_lastError.insert(activeKey, reason);
        m_backoff.remove(activeKey); // il était là il y a un instant : on le rappelle tout de suite
        emit peerLost(activeKey);
        m_peerPresence.remove(activeKey); // ceux qu'il voyait ne sont plus joignables par lui
        m_peerFiles.remove(activeKey);
        m_serveQueue.remove(activeKey);
        dropRequests(activeKey); // les autres sources prennent le relais
        m_chunkMs.remove(activeKey);
        QTimer::singleShot(0, this, &GroupNode::pumpDownloads);
        if (m_typing.remove(activeKey) > 0)
            emit typingChanged();
        m_presenceTimer.start();
        checkQuietDrops();
        announceDropLater(activeKey, reason);
        QTimer::singleShot(m_timing.redialDelayMs, this, &GroupNode::connectToMembers);
    }
    emit stateChanged();
}

void GroupNode::announceDropLater(const QString &onion, const QString &reason)
{
    // La déconnexion n'est annoncée que si le membre ne revient pas dans le délai de grâce
    const quint64 token = ++m_dropToken;
    m_dropped.insert(onion, {reason, token});
    QTimer::singleShot(m_timing.presenceGraceMs, this, [this, onion, token] {
        const auto it = m_dropped.constFind(onion);
        if (it == m_dropped.cend() || it->token != token)
            return;
        const QString why = it->reason;
        m_dropped.erase(it);
        if (m_active.contains(onion))
            return;
        // Toujours joignable par un autre membre : annoncé seulement quand il ne l'est plus
        if (relayedOnline().contains(onion))
            m_quietDrops.insert(onion, why);
        else
            emit presenceChanged(onion, m_group.nickOf(onion), false, why);
    });
}

void GroupNode::setActive(PeerConnection *c)
{
    m_pending.removeOne(c);
    const QString dialed = m_attempts.key(c);
    if (!dialed.isEmpty())
        m_attempts.remove(dialed);

    const QString onion = c->peerOnion();
    if (!isValidOnion(onion) || onion == m_ownOnion) {
        c->close();
        return;
    }
    // En sortie, Tor garantit qu'on a joint l'adresse appelée : le pair doit annoncer celle-là
    if (!dialed.isEmpty() && dialed != onion) {
        c->close();
        return;
    }
    // Exclu : on lui montre la chaîne qui l'établit (il saura pourquoi), puis on ferme
    if (const auto h = head(); h && h->isExcluded(onion)) {
        if (c->peerVersion() >= Governance::Version)
            sendGovernance(c);
        c->close(); // après envoi (la fermeture vide le tampon)
        return;
    }
    // Ancien secret : réservé aux membres déjà connus (un vieux code d'invitation ne fait plus entrer)
    if (c->secretIndex() > 0 && m_group.pinnedKey(onion).isEmpty()) {
        c->close();
        return;
    }
    // La signature du hello prouve la possession de la clé ; elle doit être celle connue pour ce membre. Composée
    // par nous, la connexion confirme la clé (Tor garantit l'adresse jointe) : elle remplace une clé seulement
    // proposée par la liste d'un autre membre
    if (!pinKey(onion, c->peerIdentityKey(), !dialed.isEmpty())) {
        if (!m_identityWarned.contains(onion)) {
            m_identityWarned.insert(onion);
            emit identityRejected(onion, c->peerNickname());
        }
        c->close();
        return;
    }

    if (c->peerVersion() >= Protocol::GroupBindingVersion)
        m_group.noteBound(onion, now()); // ses enregistrements sans lien à la conversation : refusés désormais
    if (c->peerVersion() >= Governance::LeaveVersion)
        m_group.noteLeaveBound(onion); // de même pour l'annonce de son départ

    // Revenu pendant le délai de grâce : la coupure passe inaperçue
    const bool graceReturn = m_dropped.remove(onion) > 0;
    const bool quietReturn = m_quietDrops.remove(onion) > 0;
    const bool wasOnline = m_active.contains(onion) || graceReturn || quietReturn;
    if (PeerConnection *old = m_active.value(onion); old && old != c) {
        // Appels croisés : les deux côtés gardent la même connexion
        auto initiator = [this](PeerConnection *p) { return p->isOutgoing() ? m_ownOnion : p->peerOnion(); };
        if (ConnectionPolicy::keepExisting(initiator(old), initiator(c))) {
            c->close();
            return;
        }
        m_active.insert(onion, c); // avant close() : le signal closed de l'ancienne ne compte pas
        old->close();
    }
    m_active.insert(onion, c);
    m_lastError.remove(onion);
    m_backoff.remove(onion);

    const bool isNew = mergeMember(onion, c->peerNickname()) || replaceUnseenMember(onion, c->peerNickname());
    m_seen.insert(onion);
    if (dialed.isEmpty())
        confirmByCallback(onion);
    if (isNew)
        emit memberAdded(onion, c->peerNickname(), true);
    else if (!wasOnline)
        emit presenceChanged(onion, c->peerNickname(), true, {});

    m_group.setDeparted(onion, false); // revenu
    // Échange des listes de membres : chacun découvre ceux qu'il ne connaît pas encore (et leurs clés)
    c->send(membersMessage());
    // Puis la gouvernance, dont il peut alors vérifier les auteurs ; un membre revenu avec l'ancien
    // secret reçoit le nouveau
    if (c->peerVersion() >= Governance::Version)
        sendGovernance(c);
    sendName(c);
    sendConversationAvatar(c);
    sendAvatarInventory(c);
    sendCertificates(c);
    promoteMyDevices();
    if (isNew)
        broadcast(membersMessage(), c);
    sendInventories({c}); // après la liste des membres : les clés des auteurs sont connues
    if (c->peerVersion() >= Protocol::FilesVersion) {
        QStringList ids = m_files->complete();
        ids += m_downloads.keys(); // en cours : il peut déjà profiter des morceaux reçus
        advertiseFiles(ids, c);
    }
    emit peerReady(onion);       // reprise de la console partagée
    c->send(presenceMessage());
    if (!wasOnline) {
        m_presenceTimer.start(); // les autres apprennent qu'on le voit
        // Une connexion vient d'aboutir : le réseau fonctionne, inutile de faire attendre les autres
        if (!m_backoff.isEmpty()) {
            m_backoff.clear();
            connectToMembers();
            return; // connectToMembers signale le changement d'état
        }
    }
    emit stateChanged();
}

QList<PeerConnection *> GroupNode::activePeers(int minVersion, PeerConnection *except) const
{
    QList<PeerConnection *> peers;
    for (PeerConnection *p : m_active)
        if (p != except && p->peerVersion() >= minVersion)
            peers << p;
    return peers;
}

void GroupNode::broadcast(const QJsonObject &obj, PeerConnection *except, int minVersion)
{
    for (PeerConnection *p : activePeers(minVersion, except))
        p->send(obj);
}

void GroupNode::closeAll()
{
    const QList<PeerConnection *> all = m_active.values() + m_attempts.values() + m_pending + m_checks.values();
    m_active.clear();
    m_attempts.clear();
    m_pending.clear();
    m_checks.clear();
    m_dropped.clear();
    m_backoff.clear();
    m_peerPresence.clear();
    m_quietDrops.clear();
    m_typing.clear();
    m_peerFiles.clear();
    m_serveQueue.clear();
    for (Download &d : m_downloads)
        d.inFlight.clear();
    m_chunkMs.clear();
    m_sentAt.clear();
    m_inventoryAt.clear();
    for (const PeerConnection *c : all)
        if (c->isReady())
            emit peerLost(c->peerOnion());
    emit allClosed(); // plus aucune connexion (réseau arrêté, groupe quitté)
    for (PeerConnection *c : all)
        c->close();
}

// ---------------------------------------------------------------- Présence relayée

QJsonObject GroupNode::presenceMessage() const
{
    QJsonArray on;
    for (auto it = m_active.cbegin(); it != m_active.cend(); ++it)
        on.append(it.key());
    return {{"t", "presence"}, {"on", on}};
}

QHash<QString, QString> GroupNode::relayedOnline() const
{
    const QList<QString> active = m_active.keys();
    return ConnectionPolicy::relayedOnline(m_peerPresence, QSet<QString>(active.cbegin(), active.cend()),
                                           m_ownOnion);
}

void GroupNode::checkQuietDrops()
{
    if (m_quietDrops.isEmpty())
        return;
    const QHash<QString, QString> relayed = relayedOnline();
    for (auto it = m_quietDrops.begin(); it != m_quietDrops.end();) {
        if (!m_active.contains(it.key()) && !relayed.contains(it.key())) {
            emit presenceChanged(it.key(), m_group.nickOf(it.key()), false, it.value());
            it = m_quietDrops.erase(it);
        } else {
            ++it;
        }
    }
}

// ---------------------------------------------------------------- Synchronisation

qint64 GroupNode::syncCutoff() const
{
    return History::syncCutoff(now(), m_group.clearedBefore());
}

namespace {

bool isMessagePart(const QJsonObject &msg)
{
    return !Apps::isGame(msg);
}

} // namespace

void GroupNode::sendInventories(const QList<PeerConnection *> &peers) const
{
    const qint64 cutoff = syncCutoff();
    std::optional<QJsonArray> all, messages, records; // calculés pour le premier qui en a besoin
    for (PeerConnection *p : peers) {
        if (p->peerVersion() < History::SplitVersion) {
            if (!all)
                all = History::inventory(m_store, cutoff);
            p->send({{"t", "inv"}, {"ids", *all}});
            continue;
        }
        if (!messages) {
            messages = History::inventory(m_store, cutoff, History::MaxInventory, &isMessagePart);
            records = History::inventory(m_store, cutoff, History::MaxInventory, &Apps::isGame);
        }
        p->send({{"t", "inv"}, {"ids", *messages}});
        p->send({{"t", "inv-game"}, {"ids", *records}});
    }
}

bool GroupNode::takeInventory(PeerConnection *c, const QString &type)
{
    // Chacun envoie les siens à la connexion, puis une fois par intervalle (cf. sendInventories) : en recevoir plus
    // souvent ne sert à rien, et chacun coûte un parcours de tout l'historique
    const qint64 t = now();
    qint64 &last = m_inventoryAt[c][type];
    if (last && t - last < m_timing.syncIntervalMs / 2)
        return false;
    last = t;
    return true;
}

void GroupNode::sendBatches(PeerConnection *c, const QList<QJsonObject> &messages)
{
    const qint64 cutoff = History::cutoffFor(syncCutoff(), m_group.firstSeen(c->peerOnion()));
    QList<QJsonObject> toSend = messages;
    if (c->peerVersion() < Reactions::Version) // il ne saurait pas quoi en faire
        toSend.erase(std::remove_if(toSend.begin(), toSend.end(), &Reactions::isReaction), toSend.end());
    if (c->peerVersion() < Edits::Version)
        toSend.erase(std::remove_if(toSend.begin(), toSend.end(), &Edits::isEdit), toSend.end());
    if (c->peerVersion() < Apps::Version)
        toSend.erase(std::remove_if(toSend.begin(), toSend.end(), &Apps::isGame), toSend.end());
    // Déjà envoyé il y a peu sur cette connexion : pas renvoyé (moitié de l'intervalle d'inventaire, pour qu'il
    // reparte au suivant s'il s'est perdu)
    const qint64 t = now(), recent = t - m_timing.syncIntervalMs / 2;
    QHash<QString, qint64> &sent = m_sentAt[c];
    for (auto it = sent.begin(); it != sent.end();)
        it = it.value() <= recent ? sent.erase(it) : std::next(it);
    toSend.erase(std::remove_if(toSend.begin(), toSend.end(),
                                [&sent](const QJsonObject &m) { return sent.contains(Protocol::Message::id(m)); }),
                 toSend.end());
    for (const QJsonArray &batch : History::batches(toSend, cutoff)) {
        for (const QJsonValue &m : batch)
            sent.insert(Protocol::Message::id(m.toObject()), t);
        c->send({{"t", "sync"}, {"m", batch}});
    }
}

void GroupNode::receiveSync(PeerConnection *from, const QJsonArray &messages)
{
    QList<QJsonObject> accepted, received;
    const qint64 cutoff = syncCutoff();
    for (const QJsonValue &v : messages) {
        const QJsonObject m = Protocol::Message::knownFields(v.toObject());
        const QString id = Protocol::Message::id(m);
        if (!Protocol::Message::wellFormed(m, now()) || m_store.contains(id) || Protocol::Message::timestamp(m) < cutoff)
            continue;
        const bool mine = !m_ownOnion.isEmpty() && m.value("a").toString() == m_ownOnion;
        if (!boundHere(m))
            continue; // signé pour une autre conversation (les nôtres aussi : un membre commun aux deux les rejouerait)
        if (Reactions::isReaction(m)) {
            if (verifyReaction(m, mine) && acceptReaction(m, mine, true))
                accepted.append(m);
            continue;
        }
        if (Edits::isEdit(m)) {
            if (Edits::verify(m, authorKey(m, mine)) && acceptEdit(m, mine, true))
                accepted.append(m);
            continue;
        }
        if (Apps::isGame(m)) {
            if (Apps::verify(m, authorKey(m, mine)) && acceptGameRecord(m, mine, true))
                accepted.append(m);
            continue;
        }
        // Chaque message est vérifié avec la clé de son auteur : un membre ne peut rien inventer
        if (verify(m, mine) != Trust::Verified) {
            qWarning().noquote() << "[synchro] message rejeté, signature invalide :" << id;
            continue;
        }
        if (!mine && (m.value("x").toString().size() > Protocol::MaxTextLength || !withinLimits(m)))
            continue;
        addMessage(m, mine, Trust::Verified, true);
        accepted.append(m);
        if (!mine)
            received.append(m);
    }
    // Relais aux autres membres connectés, qui ont pu manquer ces messages eux aussi
    if (!accepted.isEmpty())
        for (PeerConnection *p : std::as_const(m_active))
            if (p != from)
                sendBatches(p, accepted);
    if (!received.isEmpty())
        emit messagesReceived(received, true);
}

// ---------------------------------------------------------------- Messages reçus

void GroupNode::onReceived(PeerConnection *c, const QJsonObject &received)
{
    const QString type = received.value("t").toString();
    static const QSet<QString> records{"msg", "react", "edit", "game"}; // gardés et relayés
    const QJsonObject o = records.contains(type) ? Protocol::Message::knownFields(received) : received;
    if (type.startsWith(QLatin1String("term-"))) {
        emit terminalMessage(c->peerOnion(), o);
    } else if (type.startsWith(QLatin1String("pw-"))) {
        emit passwordMessage(c->peerOnion(), o); // coffre partagé de la conversation (cf. passwordsync.h)
    } else if (type.startsWith(QLatin1String("self-"))) {
        if (m_group.isMyDevice(c->peerOnion())) // synchronisation entre nos postes (cf. devicesync.h)
            emit selfMessage(c->peerOnion(), o);
    } else if (type == "members") {
        onMembers(c, o);
    } else if (type == "presence") {
        onPresence(c, o);
    } else if (type == "inv") { // seulement les messages, à partir de la version 20 (cf. History::SplitVersion)
        const bool split = c->peerVersion() >= History::SplitVersion;
        if (takeInventory(c, type))
            sendBatches(c, History::missing(m_store, o.value("ids").toArray(), split ? &isMessagePart : nullptr));
    } else if (type == "inv-game") {
        if (takeInventory(c, type))
            sendBatches(c, History::missing(m_store, o.value("ids").toArray(), &Apps::isGame));
    } else if (type == "sync") {
        receiveSync(c, o.value("m").toArray());
    } else if (type == "react") {
        const QString id = Protocol::Message::id(o);
        if (!Protocol::Message::wellFormed(o, now()) || m_store.contains(id) || !verifyReaction(o, false)
            || !boundHere(o))
            return;
        if (acceptReaction(o, false, true))
            broadcast(o, c, Reactions::Version); // relais, comme les messages
    } else if (type == "edit") {
        const QString id = Protocol::Message::id(o);
        if (!Protocol::Message::wellFormed(o, now()) || m_store.contains(id) || !Edits::verify(o, authorKey(o, false))
            || !boundHere(o))
            return;
        if (acceptEdit(o, false, true))
            broadcast(o, c, Edits::Version); // relais, comme les messages
    } else if (type == "game") {
        const QString id = Protocol::Message::id(o);
        // Pas plus vieux que ce qu'on synchronise (30 jours, historique vidé) : comme par « sync »
        if (!Protocol::Message::wellFormed(o, now()) || m_store.contains(id) || !Apps::isGame(o)
            || Protocol::Message::timestamp(o) < syncCutoff() || !Apps::verify(o, authorKey(o, false))
            || !boundHere(o))
            return;
        if (acceptGameRecord(o, false, true))
            broadcast(o, c, Apps::Version); // relais, comme les messages
    } else if (type == "gov") {
        onGovernance(c, o);
    } else if (type == "gov-secret") {
        onSecret(c, o);
    } else if (type == "gov-leave") {
        onLeave(c, o);
    } else if (type == "conv-name") {
        onName(c, o);
    } else if (type == "devices") {
        onCertificates(c, o);
    } else if (type == "conv-avatar") {
        onConversationAvatar(c, o);
    } else if (type == "avatar-have") {
        onAvatarInventory(c, o);
    } else if (type == "avatar") {
        onAvatar(c, o);
    } else if (type == "conv-invite") {
        onDirectInvitation(c, o);
    } else if (type == "typing") {
        onPeerTyping(c);
    } else if (type == "file-have") {
        onFileHave(c, o);
    } else if (type == "file-want") {
        onFileWant(c, o);
    } else if (type == "file-chunk") {
        onFileChunk(c, o);
    } else if (type == "file-none") {
        onFileNone(c, o);
    } else if (type == "msg") {
        onChatMessage(c, o);
    }
}

void GroupNode::onMembers(PeerConnection *c, const QJsonObject &o)
{
    bool changed = false;
    for (const QJsonValue &v : o.value("m").toArray()) {
        const QJsonObject m = v.toObject();
        const QString onion = m["o"].toString();
        if (onion == m_ownOnion)
            continue;
        if (m_group.hasDeparted(onion) || (head() && head()->isExcluded(onion)))
            continue; // parti ou exclu : pas réintroduit par la liste d'un autre
        if (!m_group.isMember(onion) && m_group.members().size() >= GroupStore::MaxMembers)
            continue; // groupe complet : rien d'épinglé (le trousseau ne grossit pas sans fin)
        // Clé proposée seulement (cf. GroupStore::pinKey) ; présenté sans clé, ou avec une autre que celle
        // connue : ignoré
        if (!pinKey(onion, Protocol::fromB64(m["k"]))) {
            qWarning().noquote() << "[identité] clé refusée pour" << onion.left(8);
            continue;
        }
        const QString nick = Protocol::cleanNick(m["n"].toString()); // affiché : jamais brut
        if (mergeMember(onion, nick)) {
            changed = true;
            emit memberAdded(onion, nick, false);
        }
    }
    if (changed) {
        broadcast(membersMessage(), c);
        connectToMembers();
    }
    emit stateChanged(); // un pseudo a pu changer
}

void GroupNode::onPresence(PeerConnection *c, const QJsonObject &o)
{
    const QString from = m_active.key(c);
    if (from.isEmpty())
        return; // connexion remplacée entre-temps
    QSet<QString> seen;
    for (const QJsonValue &v : o.value("on").toArray()) {
        const QString onion = v.toString();
        if (onion != from && m_group.isMember(onion))
            seen.insert(onion);
    }
    const QSet<QString> before = m_peerPresence.value(from);
    m_peerPresence.insert(from, seen);
    // Un membre vient d'apparaître chez un autre : il est en ligne, on l'appelle sans attendre
    bool redial = false;
    for (const QString &onion : std::as_const(seen))
        if (!before.contains(onion) && !m_active.contains(onion) && !m_attempts.contains(onion)) {
            m_backoff.remove(onion);
            redial = true;
        }
    checkQuietDrops();
    if (redial)
        connectToMembers();
    else
        emit stateChanged();
}

void GroupNode::onChatMessage(PeerConnection *c, const QJsonObject &o)
{
    const QString id = Protocol::Message::id(o);
    if (!Protocol::Message::wellFormed(o, now()) || m_seenIds.contains(id) || m_store.contains(id))
        return;
    if (verify(o, false) != Trust::Verified || !boundHere(o)) {
        emit invalidMessage(Protocol::cleanNick(o.value("n").toString()));
        return;
    }
    if (o.value("x").toString().size() > Protocol::MaxTextLength || !withinLimits(o))
        return; // aucune version ne laisse écrire plus long
    // Retenu seulement une fois vérifié : sinon un faux ferait ignorer le vrai, qui porte le même identifiant
    if (m_seenIds.size() > MaxSeenIds)
        m_seenIds.clear();
    m_seenIds.insert(id);
    addMessage(o, false, Trust::Verified, true);

    const QString authorOnion = o.value("a").toString();
    if (m_typing.remove(authorOnion) > 0) // il a fini d'écrire
        emit typingChanged();
    // L'auteur vient d'écrire (message relayé) : il est en ligne, inutile d'attendre pour le rappeler
    if (!m_active.contains(authorOnion) && m_backoff.remove(authorOnion) > 0)
        connectToMembers();

    // Relais : au cas où un membre ne serait pas encore relié directement à l'auteur
    broadcast(o, c);
    emit messagesReceived({o}, false);
}

void GroupNode::onPeerTyping(PeerConnection *c)
{
    const QString from = m_active.key(c);
    if (from.isEmpty())
        return;
    m_typing.insert(from, now() + m_timing.typingShownMs);
    if (!m_typingTimer.isActive())
        m_typingTimer.start();
    emit typingChanged();
}

// ---------------------------------------------------------------- Réactions

void GroupNode::react(const QString &id, const QString &emoji)
{
    if (id.isEmpty() || m_ownOnion.isEmpty() || !m_group.inGroup() || !Reactions::Allowed.contains(emoji))
        return;
    const bool on = !m_reactions.mineOn(id, emoji); // la nôtre est déjà là : on la retire
    QJsonObject r = Reactions::create(m_group.identitySeed(), m_ownOnion, id, emoji, on,
                                        m_reactions.nextTimestamp(id, m_ownOnion, emoji, now()));
    bind(r);
    acceptReaction(r, true, true);
    broadcast(r, nullptr, Reactions::Version);
}

bool GroupNode::verifyReaction(const QJsonObject &r, bool mine) const
{
    return Reactions::verify(r, authorKey(r, mine));
}

bool GroupNode::acceptReaction(const QJsonObject &r, bool mine, bool save)
{
    const QString id = Protocol::Message::id(r);
    if (id.isEmpty() || m_store.contains(id) || (save && !mine && !withinLimits(r)))
        return false;
    m_store.insert(id, History::stored(r, mine)); // synchronisée comme les messages
    m_seenIds.insert(id);
    countRecord(r, mine, !save);
    if (m_reactions.apply(r, mine))
        emit reactionsChanged(Reactions::target(r));
    if (save)
        appendToHistoryFile(r, mine);
    return true;
}

// ---------------------------------------------------------------- Jeux

QJsonObject GroupNode::sendGameRecord(const QString &game, const QString &round, const QString &kind,
                                      const QString &payload, qint64 timestampMs)
{
    if (m_ownOnion.isEmpty() || !m_group.inGroup())
        return {};
    const qint64 ts = timestampMs > 0 ? qMin(timestampMs, now()) : now();
    QJsonObject r = Apps::create(m_group.identitySeed(), m_ownOnion, game, round, kind, payload, ts);
    bind(r);
    if (!Apps::verify(r, m_group.identityKey()) || !acceptGameRecord(r, true, true))
        return {}; // contenu trop long, nom vide…
    broadcast(r, nullptr, Apps::Version); // sans personne en ligne, il partira à la prochaine synchronisation
    return r;
}

QList<QJsonObject> GroupNode::gameRecords(const QString &game) const
{
    return m_gamesByGame.value(game);
}

quint64 GroupNode::gamesRevision(const QString &game) const
{
    return qMax(m_gameRevisions.value(game), m_gamesClearedAt);
}

QString GroupNode::playerOf(const QString &onion) const
{
    const bool self = !onion.isEmpty() && (onion == m_ownOnion || m_ownAuthors.contains(onion));
    if (self)
        return ownPlayer();
    const QByteArray person = m_group.personOf(onion);
    return person.isEmpty() ? onion : QString::fromLatin1(person.toHex());
}

QString GroupNode::ownPlayer() const
{
    const QByteArray person = m_group.personKey();
    if (!person.isEmpty())
        return QString::fromLatin1(person.toHex());
    return !m_ownOnion.isEmpty() || m_ownAuthors.isEmpty() ? m_ownOnion : *m_ownAuthors.cbegin();
}

int GroupNode::playerCount() const
{
    QSet<QString> players{ownPlayer()};
    for (const Member &m : m_group.members())
        players.insert(playerOf(m.onion));
    return int(players.size());
}

bool GroupNode::acceptGameRecord(const QJsonObject &r, bool mine, bool save)
{
    const QString id = Protocol::Message::id(r);
    if (id.isEmpty() || m_store.contains(id))
        return false;
    // Pas plus de Apps::MaxRecentPerAuthor par auteur et par jeu sur la fenêtre de synchronisation, ni de
    // Apps::MaxRecentAllGames tous jeux confondus (les nôtres : sans borne). Les dates sorties de la fenêtre ne sont
    // retirées qu'à la borne atteinte
    const QString author = limitedAs(r.value("a").toString());
    const QString perGame = Apps::game(r) + QLatin1Char('\n') + author;
    const qint64 ts = Protocol::Message::timestamp(r);
    const auto full = [this, ts](QList<qint64> &recent, int max) {
        if (recent.size() < max)
            return false;
        const qint64 cutoff = syncCutoff();
        recent.erase(std::remove_if(recent.begin(), recent.end(), [cutoff](qint64 t) { return t < cutoff; }),
                     recent.end());
        return ts >= cutoff && recent.size() >= max;
    };
    // Le total d'abord : refusé, un nouveau nom de jeu n'ajoute même pas d'entrée
    if (!mine
        && (full(m_gameRecentAll[author], Apps::MaxRecentAllGames)
            || full(m_gameRecent[perGame], Apps::MaxRecentPerAuthor))) {
        qWarning().noquote() << "[jeux] enregistrement refusé, trop nombreux pour cet auteur :" << Apps::game(r);
        return false;
    }
    m_gameRecentAll[author] << ts;
    m_gameRecent[perGame] << ts;
    m_store.insert(id, History::stored(r, mine)); // synchronisé comme les messages
    m_seenIds.insert(id);
    m_games << History::stored(r, mine);
    m_gamesByGame[Apps::game(r)] << m_games.constLast();
    m_gameRevisions.insert(Apps::game(r), ++m_gamesRevision);
    if (mine)
        m_ownAuthors.insert(r.value("a").toString());
    if (save)
        appendToHistoryFile(r, mine);
    emit gameRecordAdded(r, mine);
    return true;
}

// ---------------------------------------------------------------- Modifications et suppressions

bool GroupNode::canEdit(const QString &id) const
{
    const QJsonObject stored = m_store.value(id);
    if (id.isEmpty() || stored.isEmpty() || Reactions::isReaction(stored) || Edits::isEdit(stored)
        || Apps::isGame(stored) || (!stored.value("mine").toBool() && !isAdmin()))
        return false;
    const auto latest = latestEdit(stored);
    return !latest || !latest->deleted;
}

bool GroupNode::editMessage(const QString &id, const QString &text)
{
    const QString trimmed = text.trimmed();
    if (m_ownOnion.isEmpty() || !m_group.inGroup() || !canEdit(id) || trimmed.isEmpty()
        || trimmed.size() > Edits::MaxTextLength)
        return false;
    QJsonObject r = Edits::create(m_group.identitySeed(), m_ownOnion, id, trimmed, false, now());
    bind(r);
    acceptEdit(r, true, true);
    broadcast(r, nullptr, Edits::Version);
    return true;
}

bool GroupNode::deleteMessage(const QString &id)
{
    if (m_ownOnion.isEmpty() || !m_group.inGroup() || !canEdit(id))
        return false;
    QJsonObject r = Edits::create(m_group.identitySeed(), m_ownOnion, id, {}, true, now());
    bind(r);
    acceptEdit(r, true, true);
    broadcast(r, nullptr, Edits::Version);
    return true;
}

std::optional<Edits::Latest> GroupNode::latestEdit(const QJsonObject &msg) const
{
    // Seules comptent les modifications de l'auteur du message et des administrateurs (signatures vérifiées)
    return m_edits.latest(Protocol::Message::id(msg), editors(msg));
}

QStringList GroupNode::editors(const QJsonObject &msg) const
{
    // L'auteur, les administrateurs actuels, et ceux qui l'étaient quand le message a été posté (sa date est
    // signée par son auteur) : une modération reste valable si son auteur est retiré ensuite, mais un ancien
    // administrateur ne touche pas aux messages postés après son retrait. Tous les membres en jugent de même.
    QStringList out{msg.value("a").toString()};
    const qint64 posted = Protocol::Message::timestamp(msg);
    const Governance::Record *atPost = nullptr;
    for (const Governance::Record &r : m_chain)
        if (r.ts <= posted)
            atPost = &r;
    for (const Governance::Record *r : {atPost, m_chain.isEmpty() ? nullptr : &m_chain.last()})
        if (r)
            for (const QString &a : r->admins)
                if (!out.contains(a))
                    out << a;
    return out;
}

bool GroupNode::acceptEdit(const QJsonObject &r, bool mine, bool save)
{
    const QString id = Protocol::Message::id(r);
    if (id.isEmpty() || m_store.contains(id) || (save && !mine && !withinLimits(r)))
        return false;
    m_store.insert(id, History::stored(r, mine)); // synchronisée comme les messages
    m_seenIds.insert(id);
    countRecord(r, mine, !save);
    if (m_edits.apply(r))
        emit messageEdited(Edits::target(r));
    if (save)
        appendToHistoryFile(r, mine);
    return true;
}
