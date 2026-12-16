#include "groupnode.h"
#include "protocol.h"
#include "groupnode_p.h"

#include "avatar.h"
#include "person.h"
#include "crypto.h"
#include "invitation.h"
#include "peerconnection.h"

#include <QDebug>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>

// GroupNode : gouvernance (administrateurs, exclusions, secret), nom et avatar de la conversation, invitations directes, avatars des membres (le reste de GroupNode : groupnode.cpp)

using GroupNodePrivate::now;
using Protocol::isValidOnion;

// ---------------------------------------------------------------- Gouvernance

std::optional<Governance::Record> GroupNode::head() const
{
    return m_chain.isEmpty() ? std::nullopt : std::optional<Governance::Record>(m_chain.last());
}

QString GroupNode::groupId() const
{
    return m_chain.isEmpty() ? QString() : m_chain.first().hash();
}

bool GroupNode::isAdmin(const QString &onion) const
{
    const auto h = head();
    return h && h->isAdmin(onion.isEmpty() ? m_ownOnion : onion);
}

QStringList GroupNode::admins() const
{
    const auto h = head();
    return h ? h->admins : QStringList();
}

QStringList GroupNode::excludedMembers() const
{
    const auto h = head();
    return h ? h->excluded : QStringList();
}

bool GroupNode::canGovern() const
{
    return m_group.inGroup() && !m_ownOnion.isEmpty() && (m_chain.isEmpty() || isAdmin());
}

QByteArray GroupNode::keyOf(const QString &onion) const
{
    return !m_ownOnion.isEmpty() && onion == m_ownOnion ? m_group.identityKey() : m_group.pinnedKey(onion);
}

static constexpr qsizetype MaxGovernanceBytes = 128 * 1024; // par trame (cf. PeerConnection : 256 Ko au plus)

void GroupNode::ensureGenesis()
{
    // Seulement pour un groupe que nous avons créé : un groupe d'une version précédente n'a pas de fondateur
    if (!m_chain.isEmpty() || !m_group.isFounder() || !m_group.inGroup() || m_ownOnion.isEmpty())
        return;
    const QJsonObject g = Governance::create(m_group.identitySeed(), m_ownOnion, nullptr, {}, {}, m_group.secret(), now());
    m_chain << *Governance::parse(g);
    m_group.appendGovernanceRecord(g);
}

bool GroupNode::exclude(const QString &onion, QString *error)
{
    if (onion == m_ownOnion || !Protocol::isValidOnion(onion)) {
        if (error)
            *error = tr("membre inconnu");
        return false;
    }
    QStringList excluded = excludedMembers();
    if (!excluded.contains(onion))
        excluded << onion;
    return newRecord(excluded, {}, true, error);
}

bool GroupNode::renewSecret(QString *error)
{
    return newRecord(excludedMembers(), {}, true, error);
}

bool GroupNode::setAdmin(const QString &onion, bool admin, QString *error)
{
    auto fail = [error](const QString &why) {
        if (error)
            *error = why;
        return false;
    };
    if (!Protocol::isValidOnion(onion) || (onion != m_ownOnion && !m_group.isMember(onion)))
        return fail(tr("membre inconnu"));
    if (m_chain.isEmpty() && !admin)
        return fail(tr("ce groupe n'a pas encore d'administrateur"));
    QStringList admins = m_chain.isEmpty() ? QStringList{m_ownOnion} : head()->admins;
    if (admin == admins.contains(onion))
        return fail(admin ? tr("déjà administrateur") : tr("pas administrateur"));
    if (admin)
        admins << onion;
    else
        admins.removeAll(onion);
    if (admins.isEmpty())
        return fail(tr("il faut au moins un administrateur"));
    return newRecord(excludedMembers(), admins, false, error);
}

bool GroupNode::newRecord(QStringList excluded, QStringList admins, bool renew, QString *error)
{
    if (!canGovern()) {
        if (error)
            *error = m_ownOnion.isEmpty() ? tr("réseau pas encore prêt") : tr("seul un administrateur du groupe le peut");
        return false;
    }
    // Groupe d'une version précédente : nous en devenons l'administrateur
    if (m_chain.isEmpty()) {
        const QJsonObject g =
            Governance::create(m_group.identitySeed(), m_ownOnion, nullptr, {}, {}, m_group.secret(), now());
        m_chain << *Governance::parse(g);
        m_group.appendGovernanceRecord(g);
    }
    const Governance::Record previous = m_chain.last();
    const QByteArray secret = renew ? Crypto::randomBytes(16) : m_group.secret();
    if (admins.isEmpty())
        admins = previous.admins;
    for (const QString &e : excluded)
        admins.removeAll(e);
    // Liste pleine : un administrateur hostile a pu la remplir d'adresses inventées, pour ne plus pouvoir être exclu.
    // Cèdent leur place celles que nous n'avons jamais vues, puis les plus anciennes ; jamais la dernière, demandée
    while (excluded.size() > Governance::MaxExcluded) {
        const auto unknown = std::find_if(excluded.cbegin(), excluded.cend() - 1,
                                          [this](const QString &e) { return keyOf(e).isEmpty(); });
        excluded.removeAt(unknown == excluded.cend() - 1 ? 0 : int(unknown - excluded.cbegin()));
    }
    const QJsonObject r =
        Governance::create(m_group.identitySeed(), m_ownOnion, &previous, admins, excluded, secret, now());
    const auto parsed = Governance::parse(r);
    if (!parsed) {
        if (error)
            *error = tr("trop d'administrateurs (%1 au plus)").arg(Governance::MaxAdmins);
        return false;
    }
    m_chain << *parsed;
    m_group.appendGovernanceRecord(r);
    if (renew) {
        // L'ancien secret reste accepté un moment : les absents reviendront avec, et recevront le nouveau
        m_group.retireSecret(m_group.secret(), now() + Governance::SecretGraceMs);
        m_group.setSecret(secret);
    }
    applyRecord(previous, m_chain.last());
    for (PeerConnection *p : activePeers(Governance::Version))
        sendGovernance(p);
    if (renew)
        emit secretRenewed(m_group.nickname());
    emit stateChanged();
    return true;
}

void GroupNode::sendGovernance(PeerConnection *c)
{
    if (m_chain.isEmpty())
        return;
    // Avec la clé de chaque auteur : un fondateur ou un administrateur parti depuis n'est plus dans la liste des
    // membres, et un nouveau venu ne pourrait pas vérifier ses enregistrements (cf. onGovernance)
    QJsonArray records;
    QJsonObject keys;
    // En plusieurs trames au besoin : une chaîne trop longue pour une seule ne partirait plus du tout
    qsizetype bytes = 0;
    for (const Governance::Record &r : std::as_const(m_chain)) {
        const qsizetype size = QJsonDocument(r.json).toJson(QJsonDocument::Compact).size() + 200; // et sa clé
        if (bytes + size > MaxGovernanceBytes && !records.isEmpty()) {
            c->send({{"t", "gov"}, {"records", records}, {"keys", keys}});
            records = {};
            keys = {};
            bytes = 0;
        }
        bytes += size;
        records.append(r.json);
        if (const QByteArray k = keyOf(r.author); !k.isEmpty())
            keys.insert(r.author, Protocol::toB64(k));
    }
    c->send({{"t", "gov"}, {"records", records}, {"keys", keys}});
    // Le secret en vigueur, seulement à un membre non exclu, et s'il a changé depuis la création
    const QString peer = c->peerOnion();
    if (m_chain.last().seq > 0 && !m_chain.last().isExcluded(peer)
        && Governance::secretHash(m_group.secret()) == m_chain.last().secretHash)
        c->send({{"t", "gov-secret"}, {"seq", m_chain.last().seq}, {"k", Protocol::toB64(m_group.secret())}});
}

bool GroupNode::integrateRecords(const QJsonArray &records, const QJsonObject &keys)
{
    bool advanced = false;
    for (const QJsonValue &v : records) {
        const QJsonObject r = v.toObject();
        const auto parsed = Governance::parse(r);
        if (!parsed)
            return advanced;
        if (parsed->seq < m_chain.size()) {
            if (m_chain.at(parsed->seq).hash() != parsed->hash()) {
                qWarning().noquote() << "[gouvernance] chaîne divergente reçue : ignorée";
                return advanced;
            }
            continue; // déjà connu
        }
        const auto h = head();
        // Auteur inconnu : sa clé proposée sert à vérifier, et n'est retenue qu'avec un enregistrement accepté (sinon
        // une trame sans valeur remplirait le trousseau, réécrit en entier à chaque clé)
        const QByteArray known = keyOf(parsed->author);
        const QByteArray key = known.isEmpty() ? Protocol::fromB64(keys.value(parsed->author)) : known;
        if (const Governance::Check check =
                Governance::checkNext(h, r, key, h ? QString() : m_group.expectedGroupId());
            check != Governance::Check::Ok) {
            qWarning().noquote() << "[gouvernance] enregistrement refusé, seq" << parsed->seq << "raison"
                                 << int(check) << "auteur" << parsed->author.left(8)
                                 << (known.isEmpty() ? "(clé inconnue)" : "(clé connue)");
            return advanced;
        }
        if (known.isEmpty() && !pinKey(parsed->author, key))
            return advanced;
        m_chain << *parsed;
        m_group.appendGovernanceRecord(parsed->json);
        advanced = true;
        if (h)
            applyRecord(*h, *parsed);
        if (!m_group.inGroup())
            return advanced; // nous venons d'être exclus
    }
    return advanced;
}

void GroupNode::applyRecord(const Governance::Record &previous, const Governance::Record &record)
{
    const QString by = record.author == m_ownOnion ? m_group.nickname() : m_group.nickOf(record.author);
    for (const QString &onion : record.excluded) {
        if (previous.isExcluded(onion))
            continue;
        if (onion == m_ownOnion) { // c'est nous : plus aucune connexion, groupe quitté (historique gardé)
            closeAll();
            m_group.leaveGroup();
            m_chain.clear();
            emit excludedFromGroup(by);
            emit stateChanged();
            return;
        }
        const QString nick = m_group.nickOf(onion);
        QList<Member> members = m_group.members();
        members.erase(std::remove_if(members.begin(), members.end(), [&](const Member &m) { return m.onion == onion; }),
                      members.end());
        m_group.setMembers(members);
        if (PeerConnection *c = m_active.value(onion)) {
            if (c->peerVersion() >= Governance::Version)
                sendGovernance(c); // la chaîne lui apprend son exclusion
            c->close();
        }
        if (PeerConnection *c = m_attempts.value(onion))
            c->close();
        emit memberExcluded(onion, nick, by);
    }
    // Administrateurs nommés ou retirés (un exclu perd son rôle sans que ce soit annoncé à part)
    auto nickOf = [this](const QString &onion) { return onion == m_ownOnion ? m_group.nickname() : m_group.nickOf(onion); };
    for (const QString &onion : record.admins)
        if (!previous.isAdmin(onion))
            emit adminChanged(onion, nickOf(onion), true, by);
    for (const QString &onion : previous.admins)
        if (!record.isAdmin(onion) && !record.isExcluded(onion))
            emit adminChanged(onion, nickOf(onion), false, by);
}

void GroupNode::onGovernance(PeerConnection *c, const QJsonObject &o)
{
    // Clés des auteurs que nous ne connaissons pas encore, proposées comme celles de la liste des membres (cf.
    // onMembers) : jamais à la place d'une clé connue ; le premier enregistrement reste ancré par l'identifiant
    // du groupe du code d'invitation
    if (!integrateRecords(o.value("records").toArray(), o.value("keys").toObject()))
        return;
    if (!m_group.inGroup())
        return; // exclus
    promoteMyDevices(); // nous venons peut-être d'être nommé
    // Nouveaux administrateurs : leurs modérations reçues avant cet enregistrement comptent désormais
    for (const QString &target : m_edits.targets())
        emit messageEdited(target);
    // Transmis aux autres membres connectés (ceux qui ne sont reliés qu'à nous l'apprennent ainsi)
    for (PeerConnection *p : activePeers(Governance::Version, c))
        sendGovernance(p);
    emit stateChanged();
}

void GroupNode::onSecret(PeerConnection *c, const QJsonObject &o)
{
    const auto h = head();
    const QByteArray secret = Protocol::fromB64(o.value("k"));
    if (!h || o.value("seq").toInt(-1) != h->seq || secret.size() < 16
        || Governance::secretHash(secret) != h->secretHash || secret == m_group.secret())
        return; // pas le secret en vigueur, ou déjà le nôtre
    m_group.retireSecret(m_group.secret(), now() + Governance::SecretGraceMs);
    m_group.setSecret(secret);
    emit secretRenewed(h->author == m_ownOnion ? m_group.nickname() : m_group.nickOf(h->author));
    // À notre tour de le transmettre aux membres connectés qui ne l'auraient pas
    for (PeerConnection *p : activePeers(Governance::Version, c))
        sendGovernance(p);
}

void GroupNode::onLeave(PeerConnection *c, const QJsonObject &o)
{
    const QString onion = o.value("a").toString();
    const qint64 ts = Protocol::jsonInteger(o.value("ts"));
    // Signé par le membre qui part : personne ne peut annoncer le départ d'un autre. Il peut arriver par un autre
    // que lui (relayé, ou par une connexion en double pas encore écartée) : la signature suffit. Plus récent que
    // le dernier départ accepté : une annonce rejouée, après son retour, ne le fait pas repartir ; et le relais
    // s'arrête là où elle est déjà connue. Sauf si elle vient de lui et qu'il est de nouveau membre : il n'est pas
    // revenu, une connexion en cours à son départ a abouti après l'annonce relayée par un autre (cf. setActive).
    if (onion.isEmpty() || onion == m_ownOnion)
        return;
    const QString trace = QStringLiteral("[groupe] %1 départ de %2 reçu de %3").arg(m_ownOnion.left(8), onion.left(8),
                                                                                  c->peerOnion().left(8));
    const qint64 last = m_group.lastLeave(onion);
    const bool notBack = ts == last && c->peerOnion() == onion && m_group.isMember(onion);
    if (ts <= last && !notBack) {
        qInfo().noquote() << trace + QStringLiteral(" : déjà connu");
        return;
    }
    const QByteArray key = m_group.pinnedKey(onion);
    if (!Governance::verifyLeave(o, key, bindingId(), m_group.isLeaveBound(onion), now())) {
        qInfo().noquote() << trace + (key.isEmpty() ? QStringLiteral(" : clé inconnue")
                                                    : QStringLiteral(" : signature invalide, autre conversation ou périmé"));
        return;
    }
    m_group.setLastLeave(onion, ts);
    qInfo().noquote() << trace + QStringLiteral(", relayé à %1 membre(s)").arg(activePeers(Governance::Version, c).size());
    broadcast(Protocol::canonical(o, {"t", "a", "ts"}, {"s", "sg"}), c, Governance::Version); // aux membres qu'il n'a pas pu prévenir lui-même
    const QString nick = m_group.nickOf(onion);
    m_group.setDeparted(onion, true);
    QList<Member> members = m_group.members();
    members.erase(std::remove_if(members.begin(), members.end(), [&](const Member &m) { return m.onion == onion; }),
                  members.end());
    m_group.setMembers(members);
    emit memberLeft(onion, nick);
    emit stateChanged();
}

// ---------------------------------------------------------------- Conversations : nom partagé, invitations

QString GroupNode::sharedName() const
{
    return m_group.nameRecord().value("n").toString();
}

bool GroupNode::setSharedName(const QString &name, QString *error)
{
    if (m_chain.isEmpty() || !isAdmin()) {
        if (error)
            *error = tr("seul un administrateur du groupe le peut");
        return false;
    }
    // Strictement plus récent que le nom en vigueur (horloges décalées : on avance d'une milliseconde)
    const qint64 ts = std::max(now(), Protocol::jsonInteger(m_group.nameRecord().value("ts")) + 1);
    const QJsonObject r = Governance::createName(m_group.identitySeed(), m_ownOnion, groupId(), name, ts);
    m_group.setNameRecord(r);
    for (PeerConnection *p : m_active.values())
        sendName(p);
    emit sharedNameChanged(sharedName(), m_group.nickname());
    emit stateChanged();
    return true;
}

void GroupNode::sendName(PeerConnection *c)
{
    const QJsonObject r = m_group.nameRecord();
    if (!r.isEmpty() && c->peerVersion() >= Governance::NameVersion)
        c->send(r);
}

void GroupNode::onName(PeerConnection *c, const QJsonObject &o)
{
    const auto h = head();
    const QString author = o.value("a").toString();
    if (!h || !h->isAdmin(author) || o.value("ts").toDouble() <= m_group.nameRecord().value("ts").toDouble()
        || !Governance::verifyName(o, keyOf(author), groupId()))
        return; // pas d'un administrateur, pas plus récent, ou falsifié
    QJsonObject r = Protocol::canonical(o, {"n", "a", "ts"}, {"s"});
    r.insert("t", "conv-name");
    m_group.setNameRecord(r);
    for (PeerConnection *p : activePeers(0, c)) // relais, pour ceux qui ne sont reliés qu'à nous
        sendName(p);
    emit sharedNameChanged(sharedName(), author == m_ownOnion ? m_group.nickname() : m_group.nickOf(author));
    emit stateChanged();
}

// ---------------------------------------------------------------- Avatars

QByteArray GroupNode::conversationAvatar() const
{
    return Avatar::image(m_group.conversationAvatarRecord());
}

bool GroupNode::setConversationAvatar(const QByteArray &jpeg, QString *error)
{
    if (m_chain.isEmpty() || !isAdmin()) {
        if (error)
            *error = tr("seul un administrateur du groupe le peut");
        return false;
    }
    // Strictement plus récent que celui en vigueur (horloges décalées : on avance d'une milliseconde)
    const qint64 ts = std::max(now(), Avatar::timestamp(m_group.conversationAvatarRecord()) + 1);
    m_group.setConversationAvatarRecord(
        Avatar::createForConversation(m_group.identitySeed(), m_ownOnion, groupId(), jpeg, ts));
    for (PeerConnection *p : m_active.values())
        sendConversationAvatar(p);
    emit conversationAvatarChanged(jpeg.isEmpty(), m_group.nickname());
    return true;
}

void GroupNode::sendConversationAvatar(PeerConnection *c)
{
    const QJsonObject r = m_group.conversationAvatarRecord();
    if (!r.isEmpty() && c->peerVersion() >= Avatar::ConversationVersion)
        c->send(r);
}

void GroupNode::onConversationAvatar(PeerConnection *c, const QJsonObject &o)
{
    const auto h = head();
    const QString author = Avatar::author(o);
    if (!h || !h->isAdmin(author) || Avatar::timestamp(o) <= Avatar::timestamp(m_group.conversationAvatarRecord())
        || !Avatar::verifyForConversation(o, keyOf(author), groupId()))
        return; // pas d'un administrateur, pas plus récent, ou falsifié
    QJsonObject r = Protocol::canonical(o, {"a", "ts"}, {"img", "s"});
    r.insert("t", "conv-avatar");
    m_group.setConversationAvatarRecord(r);
    for (PeerConnection *p : activePeers(0, c)) // relais, pour ceux qui ne sont reliés qu'à nous
        sendConversationAvatar(p);
    emit conversationAvatarChanged(Avatar::image(r).isEmpty(),
                                   author == m_ownOnion ? m_group.nickname() : m_group.nickOf(author));
}

QJsonObject GroupNode::avatarRecordOf(const QString &onion) const
{
    if (onion.isEmpty())
        return {};
    if (onion == m_ownOnion)
        return m_group.ownAvatarTime() > 0 ? Avatar::create(m_group.identitySeed(), m_ownOnion, m_group.ownAvatar(),
                                                            m_group.ownAvatarTime())
                                           : QJsonObject();
    return m_group.avatarRecord(onion);
}

void GroupNode::sendAvatarInventory(PeerConnection *c)
{
    // Date des avatars connus (le nôtre et ceux des membres) : il nous renvoie ceux qu'il a de plus récents
    if (c->peerVersion() < Avatar::Version)
        return;
    QJsonObject have;
    if (m_group.ownAvatarTime() > 0)
        have.insert(m_ownOnion, double(m_group.ownAvatarTime()));
    for (const Member &m : m_group.members())
        if (const qint64 ts = Avatar::timestamp(m_group.avatarRecord(m.onion)); ts > 0)
            have.insert(m.onion, double(ts));
    c->send({{"t", "avatar-have"}, {"h", have}});
}

void GroupNode::onAvatarInventory(PeerConnection *c, const QJsonObject &o)
{
    // Seulement les avatars des membres de cette conversation : rien sur nos autres contacts
    const QJsonObject theirs = o.value("h").toObject();
    QStringList onions{m_ownOnion};
    for (const Member &m : m_group.members())
        if (m.onion != c->peerOnion())
            onions << m.onion;
    for (const QString &onion : std::as_const(onions)) {
        const QJsonObject r = avatarRecordOf(onion);
        if (!r.isEmpty() && Avatar::timestamp(r) > Protocol::jsonInteger(theirs.value(onion)))
            c->send(r);
    }
}

void GroupNode::onAvatar(PeerConnection *c, const QJsonObject &o)
{
    const QString author = Avatar::author(o);
    if (author == m_ownOnion || !m_group.isMember(author)
        || Avatar::timestamp(o) <= Avatar::timestamp(m_group.avatarRecord(author)) || !Avatar::verify(o, keyOf(author)))
        return; // le nôtre, pas d'un membre, pas plus récent, ou falsifié
    QJsonObject r = Protocol::canonical(o, {"a", "ts"}, {"img", "s"});
    r.insert("t", "avatar");
    m_group.setAvatarRecord(author, r);
    broadcast(r, c, Avatar::Version); // relais, pour ceux qui ne sont reliés qu'à nous
    emit avatarChanged(author);
}

void GroupNode::publishAvatar()
{
    const QJsonObject r = avatarRecordOf(m_ownOnion);
    if (r.isEmpty())
        return;
    broadcast(r, nullptr, Avatar::Version);
    emit avatarChanged(m_ownOnion);
}

bool GroupNode::canInviteDirectly(const QString &onion) const
{
    const PeerConnection *c = m_active.value(onion);
    return c && c->peerVersion() >= Governance::NameVersion;
}

bool GroupNode::inviteDirectly(const QString &onion, const Invitation &invitation, const QString &name)
{
    if (!canInviteDirectly(onion) || invitation.onion != m_ownOnion)
        return false;
    m_active.value(onion)->send({{"t", "conv-invite"},
                                 {"c", invitation.toCode()},
                                 {"n", name.trimmed().left(Governance::MaxNameLength)}});
    return true;
}

void GroupNode::onDirectInvitation(PeerConnection *c, const QJsonObject &o)
{
    const auto inv = Invitation::fromCode(o.value("c").toString());
    const QString from = m_active.key(c);
    // Seulement pour sa propre conversation : son adresse et sa clé d'identité (celle de cette connexion)
    if (!inv || from.isEmpty() || inv->onion != from || inv->identityKey != c->peerIdentityKey()
        || m_group.acceptedSecrets(now()).contains(inv->secret))
        return;
    emit directInvitation(from, c->peerNickname(), *inv,
                          o.value("n").toString().trimmed().left(Governance::MaxNameLength));
}

// ---------------------------------------------------------------- Postes liés

QJsonObject GroupNode::ownCertificate() const
{
    if (m_ownOnion.isEmpty() || m_group.personSeed().size() != 32)
        return {};
    // Parrainé par le poste qui nous a liés (cf. Person::vouch) : présenté tel quel
    const QJsonObject vouched = m_group.ownCertificate();
    if (!Person::voucher(vouched).isEmpty() && Person::personKey(vouched) == m_group.personKey()
        && Person::timestamp(vouched) == qMax<qint64>(1, m_group.personSince()))
        return vouched;
    return Person::createCertificate(m_group.personSeed(), m_group.identitySeed(), m_ownOnion,
                                     qMax<qint64>(1, m_group.personSince()));
}

static constexpr int MaxRevocationsSent = 300; // 350 octets chacune : loin de la limite d'une trame

void GroupNode::sendCertificates(PeerConnection *c)
{
    if (c->peerVersion() < Person::Version)
        return;
    QJsonArray list;
    if (const QJsonObject own = ownCertificate(); !own.isEmpty()) {
        list.append(own);
        m_group.setPersonAnnounced(); // ce poste ne pourra plus être lié à une autre personne
    }
    QJsonArray revoked; // après les certificats : chacune est vérifiée avec le certificat qu'elle révoque
    QSet<QByteArray> persons{m_group.personKey()};
    for (const Member &m : m_group.members()) {
        if (const QJsonObject cert = m_group.certificate(m.onion); !cert.isEmpty() && m.onion != c->peerOnion())
            list.append(Person::canonicalCertificate(cert));
        if (m_group.isUnlinked(m.onion)) // y compris à lui : c'est ainsi qu'il l'apprend
            revoked.append(Person::canonicalRevocation(m_group.revocation(m.onion)));
        persons.insert(m_group.personOf(m.onion));
    }
    // Postes déliés qui ne sont plus membres (exclus, partis) : un nouveau venu doit savoir que leur personne en a
    // délié, pour n'accepter d'elle que des postes parrainés. Seulement ceux vus ici : rien sur ses autres postes
    const QStringList excluded = excludedMembers();
    for (const QJsonObject &r : m_group.revocationsOf(persons)) {
        const QString onion = Person::deviceOnion(r);
        if (!m_group.isMember(onion) && (excluded.contains(onion) || m_group.firstSeen(onion) > 0)
            && revoked.size() < MaxRevocationsSent)
            revoked.append(Person::canonicalRevocation(r));
    }
    QJsonObject msg{{"t", "devices"}, {"c", list}};
    if (!revoked.isEmpty())
        msg.insert("r", revoked);
    c->send(msg);
}

void GroupNode::onCertificates(PeerConnection *c, const QJsonObject &o)
{
    QJsonArray fresh;
    // Deux passages : un poste peut être annoncé avant celui qui le parraine
    const QJsonArray received = o.value("c").toArray();
    for (qsizetype i = 0; i < 2 * received.size(); ++i) {
        const QJsonValue v = received.at(i % received.size());
        QJsonObject cert = Person::canonicalCertificate(v.toObject());
        const QString onion = Person::deviceOnion(cert);
        if (onion == m_ownOnion || !m_group.isMember(onion) || !Person::verifyCertificate(cert, keyOf(onion)))
            continue; // le nôtre, pas d'un membre, ou falsifié
        const QJsonObject known = m_group.certificate(onion);
        if (m_group.isRevokedFor(onion, Person::personKey(cert)))
            continue; // délié : définitif, même par un certificat plus récent (poste volé)
        if (known.isEmpty() && m_group.hasUnlinkedDevices(Person::personKey(cert)) && !vouchedHere(cert))
            continue; // nouveau poste d'une personne dont un poste a été délié : seulement parrainé
        // Parrain faux, ou que nous ne pouvons pas vérifier : pas gardé, sinon le vrai ne le remplacerait plus
        if (cert.contains("v") && !vouchedHere(cert))
            cert.remove("v");
        if (!known.isEmpty()) {
            if (Person::personKey(known) != Person::personKey(cert)) {
                // Un poste ne change pas de personne : refusé, comme une clé de poste différente
                if (!m_identityWarned.contains(onion)) {
                    m_identityWarned.insert(onion);
                    emit identityRejected(onion, m_group.nickOf(onion));
                }
                continue;
            }
            const bool vouchAdded = Person::timestamp(cert) == Person::timestamp(known)
                                    && Person::voucher(known).isEmpty() && vouchedHere(cert);
            if (Person::timestamp(cert) <= Person::timestamp(known) && !vouchAdded)
                continue; // déjà connu (sauf parrainage ajouté depuis)
        }
        m_group.setCertificate(onion, cert);
        fresh.append(cert);
    }
    QJsonArray revoked;
    bool ownUnlinked = false;
    for (const QJsonValue &v : o.value("r").toArray()) {
        const QJsonObject r = Person::canonicalRevocation(v.toObject());
        const QString onion = Person::deviceOnion(r);
        if (!Person::verifyRevocation(r))
            continue;
        if (onion == m_ownOnion) {
            // Délié depuis un autre de nos postes : ce poste n'est plus à notre personne
            if (!m_group.personKey().isEmpty() && Person::personKey(r) == m_group.personKey()) {
                m_group.setRevocation(onion, r);
                m_group.dropPerson();
                ownUnlinked = true;
            }
            continue;
        }
        // Poste que nous ne connaissons pas (cf. sendCertificates) : gardée à part, sous la personne qui l'a signée
        if (!m_group.isMember(onion) && m_group.certificate(onion).isEmpty()) {
            QSet<QByteArray> persons{m_group.personKey()};
            for (const Member &m : m_group.members())
                persons.insert(m_group.personOf(m.onion));
            if (m_group.noteAbsentRevocation(r, persons))
                revoked.append(r);
            continue;
        }
        // Seulement par la personne de son certificat (connu : envoyé avant), et une fois
        if (m_group.isUnlinked(onion)
            || Person::personKey(r) != Person::personKey(m_group.certificate(onion)))
            continue;
        m_group.setRevocation(onion, r);
        revoked.append(r);
    }
    if (fresh.isEmpty() && revoked.isEmpty() && !ownUnlinked)
        return;
    if (!fresh.isEmpty() || !revoked.isEmpty()) {
        QJsonObject relay{{"t", "devices"}, {"c", fresh}};
        if (!revoked.isEmpty())
            relay.insert("r", revoked);
        broadcast(relay, c, Person::Version); // relais, pour ceux qui ne sont reliés qu'à nous
    }
    promoteMyDevices();
    if (ownUnlinked)
        emit unlinked();
    emit devicesChanged();
    emit stateChanged();
}

bool GroupNode::vouchedHere(const QJsonObject &cert) const
{
    const QString by = Person::voucher(cert);
    return !by.isEmpty() && by != Person::deviceOnion(cert) && !m_group.isUnlinked(by)
           && Person::personKey(m_group.certificate(by)) == Person::personKey(cert)
           && Person::verifyVouch(cert, keyOf(by));
}

void GroupNode::publishRevocation(const QJsonObject &revocation)
{
    // Nos postes restants, parrainés par ce poste : ceux qui ne les connaissent pas encore les accepteront
    QJsonArray vouched;
    for (const QString &onion : m_group.myDevices()) {
        QJsonObject cert = m_group.certificate(onion);
        if (onion == Person::deviceOnion(revocation) || cert.isEmpty())
            continue;
        if (Person::voucher(cert).isEmpty() && !m_ownOnion.isEmpty()) {
            Person::vouch(cert, m_group.identitySeed(), m_ownOnion);
            m_group.setCertificate(onion, cert);
        }
        vouched.append(cert);
    }
    const QJsonObject msg{{"t", "devices"}, {"c", vouched}, {"r", QJsonArray{revocation}}};
    broadcast(msg, nullptr, Person::Version);
    emit devicesChanged();
    emit stateChanged();
}

void GroupNode::promoteMyDevices()
{
    if (m_chain.isEmpty() || m_ownOnion.isEmpty() || !isAdmin())
        return;
    // Un seul de nos postes administrateurs s'en charge, le premier dans l'ordre des adresses : deux nominations
    // simultanées feraient diverger la chaîne de gouvernance
    const QStringList current = admins();
    for (const QString &a : current)
        if (a < m_ownOnion && m_group.isMyDevice(a))
            return;
    QStringList done = m_group.promotedDevices();
    for (const Member &m : m_group.members()) {
        if (!m_group.isMyDevice(m.onion) || current.contains(m.onion) || done.contains(m.onion)
            || excludedMembers().contains(m.onion))
            continue;
        done << m.onion; // une fois : s'il perd ce rôle ensuite, c'est voulu
        m_group.setPromotedDevices(done);
        setAdmin(m.onion, true);
    }
}

std::optional<Invitation> GroupNode::invitationForMyDevice(const QString &onion, const QByteArray &key)
{
    if (!acceptsIncoming() || !m_group.isMyDevice(onion) || !pinKey(onion, key))
        return std::nullopt;
    m_group.shareHistoryWith(onion); // les 30 derniers jours, comme à une invitation avec partage
    m_group.setDeparted(onion, false);
    return Invitation{m_group.secret(), m_ownOnion, m_group.nickname(), m_group.identityKey(), groupId()};
}
