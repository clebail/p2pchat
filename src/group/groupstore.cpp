#include "groupstore.h"

#include "crypto.h"
#include "governance.h"
#include "person.h"
#include "protocol.h"
#include "vault.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>

#include <algorithm>

using Protocol::isValidOnion;

namespace {

QJsonObject readObject(const QSettings &s, const QString &key)
{
    return QJsonDocument::fromJson(GroupStore::readPrivate(s, key)).object();
}

void writeObject(QSettings &s, const QString &key, const QJsonObject &o)
{
    GroupStore::writePrivate(s, key, QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QJsonArray readArray(const QSettings &s, const QString &key)
{
    return QJsonDocument::fromJson(GroupStore::readPrivate(s, key)).array();
}

void writeArray(QSettings &s, const QString &key, const QJsonArray &a)
{
    GroupStore::writePrivate(s, key, QJsonDocument(a).toJson(QJsonDocument::Compact));
}

// Listes de textes (dictionnaire, nos postes nommés administrateurs) : coffre ouvert, tableau JSON chiffré ;
// sinon liste en clair, comme avant
bool isListKey(const QString &key)
{
    return key == QLatin1String("spelling/words") || key.endsWith(QLatin1String("group/promotedDevices"));
}

QStringList readList(const QSettings &s, const QString &key)
{
    const QVariant v = s.value(key);
    if (!Vault::isSealed(v))
        return v.toStringList();
    QStringList list;
    for (const QJsonValue &w : readArray(s, key))
        list << w.toString();
    return list;
}

void writeList(QSettings &s, const QString &key, const QStringList &list)
{
    if (list.isEmpty())
        s.remove(key);
    else if (Vault::current())
        writeArray(s, key, QJsonArray::fromStringList(list));
    else
        s.setValue(key, list);
}

// Enregistrements rangés par adresse onion (certificats, avatars, révocations) : sous un nom tiré de la clé si le
// coffre est ouvert, l'adresse elle-même sinon
const QStringList OnionSections{QStringLiteral("devices"), QStringLiteral("avatars"), QStringLiteral("unlinked")};

QString onionKey(const QString &section, const QString &onion)
{
    const Vault *vault = Vault::current();
    return section + '/' + (vault ? vault->hideName(onion) : onion);
}

// Chiffré, mais le coffre n'est pas ouvert : surtout ne pas remplacer la valeur
bool unreadable(const QSettings &s, const QString &key)
{
    return Vault::isSealed(s.value(key)) && !Vault::current();
}

} // namespace

// Nom complet de la clé (groupe ouvert compris) : celui auquel la valeur chiffrée est liée
static QString fullName(const QSettings &s, const QString &key)
{
    return s.group().isEmpty() ? key : s.group() + '/' + key;
}

QByteArray GroupStore::readPrivate(const QSettings &s, const QString &key)
{
    const QVariant v = s.value(key);
    if (!Vault::isSealed(v))
        return v.toByteArray();
    QByteArray plain;
    if (const Vault *vault = Vault::current(); vault && vault->openValue(v, plain, fullName(s, key)))
        return plain;
    qWarning("GroupStore : %s illisible (coffre fermé, autre clé, ou valeur venue d'ailleurs)", qPrintable(key));
    return {};
}

void GroupStore::writePrivate(QSettings &s, const QString &key, const QByteArray &value)
{
    if (const Vault *vault = Vault::current())
        s.setValue(key, vault->sealValue(value, fullName(s, key)));
    else
        s.setValue(key, value);
}

void GroupStore::moveValue(QSettings &s, const QString &from, const QString &to)
{
    const QVariant v = s.value(from);
    // Chiffrée : liée à son nom, donc rechiffrée sous le nouveau (sans coffre, illisible : déplacée telle quelle)
    if (Vault::isSealed(v) && Vault::current()) {
        QByteArray plain;
        if (Vault::current()->openValue(v, plain, fullName(s, from)))
            s.setValue(to, Vault::current()->sealValue(plain, fullName(s, to)));
    } else {
        s.setValue(to, v);
    }
    s.remove(from);
}

GroupStore::GroupStore(QSettings &settings, const QString &conversation)
    : m_settings(settings), m_conversation(conversation),
      m_prefix(conversation.isEmpty() ? QString() : "conversations/" + conversation + "/")
{
}

bool GroupStore::isPrivateKey(const QString &key)
{
    static const QRegularExpression re(QStringLiteral(
        "^(identity/(seed|person|certificate)|contact/secret|nickname|avatar/image|keyring|keyringConfirmed|boundSince|leaveBound|verified|verifiedPersons|spelling/words|tor/key|passwords/device|passwords/browser"
        "|self/conversations|unlinkedAbsent|(devices|avatars|unlinked)/[^/]+"
        "|(conversations/[^/]+/)?(group/(secret|previousSecrets|members|records|nameRecord|avatarRecord|departed|leaves"
        "|promotedDevices|expectedId)|firstSeen|name|draft|read|unread|game/[A-Za-z]+))$"));
    return re.match(key).hasMatch();
}

void GroupStore::sealPrivate(QSettings &settings)
{
    if (!Vault::current())
        return;
    // Adresses onion dans les noms de clés : remplacées
    for (const QString &section : OnionSections) {
        settings.beginGroup(section);
        const QStringList names = settings.childKeys();
        settings.endGroup();
        for (const QString &onion : names) {
            if (!isValidOnion(onion))
                continue;
            const QString from = section + '/' + onion, to = onionKey(section, onion);
            if (settings.contains(to))
                settings.remove(from);
            else
                moveValue(settings, from, to); // en clair : chiffrée ci-dessous
        }
    }
    for (const QString &key : settings.allKeys())
        if (isPrivateKey(key) && !Vault::isSealed(settings.value(key))) {
            if (isListKey(key)) // une liste, pas un texte (cf. writeList)
                writeList(settings, key, settings.value(key).toStringList());
            else
                writePrivate(settings, key, settings.value(key).toByteArray());
        }
}

void GroupStore::migrateLegacy()
{
    if (!m_settings.contains("contact/secret"))
        return;
    moveValue(m_settings, "contact/secret", "group/secret");
    const QString onion = m_settings.value("contact/onion").toString();
    if (isValidOnion(onion))
        setMembers({{onion, m_settings.value("contact/nick").toString()}});
    m_settings.remove("contact");
}

QStringList GroupStore::personalWords(const QSettings &settings)
{
    return readList(settings, "spelling/words");
}

void GroupStore::setPersonalWords(QSettings &settings, const QStringList &words)
{
    writeList(settings, "spelling/words", words);
}

QString GroupStore::nickname() const
{
    return QString::fromUtf8(readPrivate(m_settings, "nickname"));
}

void GroupStore::setNickname(const QString &nick, qint64 timestampMs)
{
    writePrivate(m_settings, "nickname", Protocol::cleanNick(nick).toUtf8());
    m_settings.setValue("nicknameTime", timestampMs > 0 ? timestampMs : QDateTime::currentMSecsSinceEpoch());
}

qint64 GroupStore::nicknameTime() const
{
    return m_settings.value("nicknameTime").toLongLong();
}

QByteArray GroupStore::secret() const
{
    return readPrivate(m_settings, key("group/secret"));
}

void GroupStore::setSecret(const QByteArray &secret)
{
    writePrivate(m_settings, key("group/secret"), secret);
}

void GroupStore::leaveGroup()
{
    m_settings.remove(key("group"));
}

void GroupStore::retireSecret(const QByteArray &secret, qint64 untilMs)
{
    QJsonArray previous = QJsonDocument::fromJson(readPrivate(m_settings, key("group/previousSecrets"))).array();
    previous.prepend(QJsonObject{{"k", Protocol::toB64(secret)}, {"until", double(untilMs)}});
    while (previous.size() > 3) // le secret actuel et trois précédents au plus
        previous.removeLast();
    writePrivate(m_settings, key("group/previousSecrets"), QJsonDocument(previous).toJson(QJsonDocument::Compact));
}

QList<QByteArray> GroupStore::acceptedSecrets(qint64 nowMs) const
{
    QList<QByteArray> out;
    if (!secret().isEmpty())
        out << secret();
    const QJsonArray previous = QJsonDocument::fromJson(readPrivate(m_settings, key("group/previousSecrets"))).array();
    for (const QJsonValue &v : previous) {
        const QJsonObject o = v.toObject();
        const QByteArray k = Protocol::fromB64(o.value("k"));
        if (!k.isEmpty() && Protocol::jsonInteger(o.value("until")) > nowMs && !out.contains(k))
            out << k;
    }
    return out;
}

QList<QJsonObject> GroupStore::governanceRecords() const
{
    QList<QJsonObject> out;
    for (const QJsonValue &v : readArray(m_settings, key("group/records")))
        out << v.toObject();
    return out;
}

void GroupStore::appendGovernanceRecord(const QJsonObject &record)
{
    QJsonArray records = readArray(m_settings, key("group/records"));
    records.append(record);
    writeArray(m_settings, key("group/records"), records);
}

bool GroupStore::isFounder() const
{
    return m_settings.value(key("group/founder")).toBool();
}

void GroupStore::setFounder(bool founder)
{
    m_settings.setValue(key("group/founder"), founder);
}

bool GroupStore::hasDeparted(const QString &onion) const
{
    return readObject(m_settings, key("group/departed")).contains(onion);
}

void GroupStore::setDeparted(const QString &onion, bool departed)
{
    QJsonObject d = readObject(m_settings, key("group/departed"));
    if (departed)
        d.insert(onion, true);
    else
        d.remove(onion);
    writeObject(m_settings, key("group/departed"), d);
}

qint64 GroupStore::lastLeave(const QString &onion) const
{
    return Protocol::jsonInteger(readObject(m_settings, key("group/leaves")).value(onion));
}

void GroupStore::setLastLeave(const QString &onion, qint64 ts)
{
    QJsonObject d = readObject(m_settings, key("group/leaves"));
    d.insert(onion, double(ts));
    writeObject(m_settings, key("group/leaves"), d);
}

QString GroupStore::expectedGroupId() const
{
    return QString::fromLatin1(readPrivate(m_settings, key("group/expectedId")));
}

void GroupStore::setExpectedGroupId(const QString &id)
{
    if (id.isEmpty())
        m_settings.remove(key("group/expectedId"));
    else
        writePrivate(m_settings, key("group/expectedId"), id.toLatin1());
}

void GroupStore::ensureIdentity()
{
    // Une graine chiffrée sans coffre ouvert n'est pas perdue : on ne la remplace pas
    if (identitySeed().size() != 32 && !unreadable(m_settings, "identity/seed"))
        writePrivate(m_settings, "identity/seed", Ed25519::generateSeed());
    if (personSeed().size() != 32 && !personUnlinked() && !unreadable(m_settings, "identity/person"))
        setPersonSeed(Ed25519::generateSeed(), QDateTime::currentMSecsSinceEpoch());
}

QByteArray GroupStore::personSeed() const
{
    return readPrivate(m_settings, "identity/person");
}

QByteArray GroupStore::personKey() const
{
    const QVariant stored = m_settings.value("identity/person");
    if (!m_personKey.valid || m_personKey.vault != Vault::current() || m_personKey.stored != stored) {
        const QByteArray seed = personSeed();
        m_personKey = {true, Vault::current(), stored, {}, seed.size() == 32 ? Ed25519::publicKey(seed) : QByteArray()};
    }
    return m_personKey.person;
}

qint64 GroupStore::personSince() const
{
    return m_settings.value("identity/personSince").toLongLong();
}

void GroupStore::setPersonSeed(const QByteArray &seed, qint64 sinceMs)
{
    writePrivate(m_settings, "identity/person", seed);
    m_settings.setValue("identity/personSince", sinceMs);
}

bool GroupStore::personAnnounced() const
{
    return m_settings.value("identity/personAnnounced").toBool();
}

void GroupStore::setPersonAnnounced()
{
    if (!personAnnounced())
        m_settings.setValue("identity/personAnnounced", true);
}

bool GroupStore::personUnlinked() const
{
    return m_settings.value("identity/unlinked").toBool();
}

void GroupStore::dropPerson()
{
    m_settings.remove("identity/person");
    m_settings.remove("identity/personSince");
    m_settings.remove("identity/certificate");
    m_settings.setValue("identity/personAnnounced", true); // plus jamais lié à une autre personne
    m_settings.setValue("identity/unlinked", true);
}

QJsonObject GroupStore::certificate(const QString &onion) const
{
    return isValidOnion(onion) ? readObject(m_settings, onionKey("devices", onion)) : QJsonObject();
}

void GroupStore::setCertificate(const QString &onion, const QJsonObject &certificate)
{
    if (isValidOnion(onion))
        writeObject(m_settings, onionKey("devices", onion), certificate);
}

QByteArray GroupStore::personOf(const QString &onion) const
{
    if (!isValidOnion(onion))
        return {};
    const QVariant certificate = m_settings.value(onionKey("devices", onion)),
                   revocation = m_settings.value(onionKey("unlinked", onion));
    const auto it = m_personOf.constFind(onion);
    if (it != m_personOf.cend() && it->vault == Vault::current() && it->stored == certificate
        && it->other == revocation)
        return it->person;
    if (m_personOf.size() > 10000) // adresses vues : bornées
        m_personOf.clear();
    const QByteArray person = isUnlinked(onion) ? QByteArray() : Person::personKey(this->certificate(onion));
    m_personOf.insert(onion, {true, Vault::current(), certificate, revocation, person});
    return person;
}

QStringList GroupStore::myDevices() const
{
    m_settings.beginGroup("devices");
    const QStringList names = m_settings.childKeys();
    m_settings.endGroup();
    QStringList mine;
    for (const QString &name : names) {
        // Le nom de clé peut être caché (cf. onionKey) : l'adresse est celle du certificat
        const QString onion = readObject(m_settings, "devices/" + name).value("o").toString();
        if (isValidOnion(onion) && onionKey("devices", onion) == "devices/" + name && isMyDevice(onion))
            mine << onion;
    }
    return mine;
}

QJsonObject GroupStore::revocation(const QString &onion) const
{
    return isValidOnion(onion) ? readObject(m_settings, onionKey("unlinked", onion)) : QJsonObject();
}

void GroupStore::setRevocation(const QString &onion, const QJsonObject &revocation)
{
    if (isValidOnion(onion))
        writeObject(m_settings, onionKey("unlinked", onion), revocation);
}

bool GroupStore::noteAbsentRevocation(const QJsonObject &revocation, const QSet<QByteArray> &persons)
{
    const QByteArray person = Person::personKey(revocation);
    const QString onion = Person::deviceOnion(revocation);
    if (person.isEmpty() || !persons.contains(person) || isRevokedFor(onion, person))
        return false;
    QJsonObject all = readObject(m_settings, "unlinkedAbsent");
    const QString name = Protocol::toB64(person);
    QJsonObject list = all.value(name).toObject();
    if (list.size() >= MaxAbsentPerPerson)
        return false; // une suffit à n'accepter de cette personne que des postes parrainés
    if (list.isEmpty() && all.size() >= MaxAbsentPersons) {
        for (auto it = all.begin(); it != all.end(); ++it)
            if (!persons.contains(Protocol::fromB64(it.key()))) { // plus aucun membre
                all.erase(it);
                break;
            }
        if (all.size() >= MaxAbsentPersons)
            return false;
    }
    list.insert(onion, revocation);
    all.insert(name, list);
    writeObject(m_settings, "unlinkedAbsent", all);
    return true;
}

bool GroupStore::isRevokedFor(const QString &onion, const QByteArray &person) const
{
    return !person.isEmpty()
           && (Person::personKey(revocation(onion)) == person
               || readObject(m_settings, "unlinkedAbsent").value(Protocol::toB64(person)).toObject().contains(onion));
}

QList<QJsonObject> GroupStore::revocationsOf(const QSet<QByteArray> &persons) const
{
    QList<QJsonObject> out;
    m_settings.beginGroup("unlinked");
    const QStringList names = m_settings.childKeys();
    m_settings.endGroup();
    for (const QString &name : names) {
        const QJsonObject r = readObject(m_settings, "unlinked/" + name);
        if (const QByteArray person = Person::personKey(r); !person.isEmpty() && persons.contains(person))
            out << r;
    }
    const QJsonObject absent = readObject(m_settings, "unlinkedAbsent");
    for (auto it = absent.constBegin(); it != absent.constEnd(); ++it)
        if (persons.contains(Protocol::fromB64(it.key())))
            for (const QJsonValue &r : it.value().toObject())
                out << r.toObject();
    return out;
}

bool GroupStore::isUnlinked(const QString &onion) const
{
    const QByteArray person = Person::personKey(revocation(onion));
    return !person.isEmpty() && person == Person::personKey(certificate(onion));
}

QJsonObject GroupStore::ownCertificate() const
{
    return readObject(m_settings, "identity/certificate");
}

void GroupStore::setOwnCertificate(const QJsonObject &certificate)
{
    writeObject(m_settings, "identity/certificate", certificate);
}

bool GroupStore::hasUnlinkedDevices(const QByteArray &person) const
{
    if (person.isEmpty())
        return false;
    if (readObject(m_settings, "unlinkedAbsent").contains(Protocol::toB64(person)))
        return true;
    m_settings.beginGroup("unlinked");
    const QStringList names = m_settings.childKeys(); // noms cachés (cf. onionKey) : la personne est dans la valeur
    m_settings.endGroup();
    for (const QString &name : names)
        if (Person::personKey(readObject(m_settings, "unlinked/" + name)) == person)
            return true;
    return false;
}

bool GroupStore::isMyDevice(const QString &onion) const
{
    const QByteArray person = personOf(onion);
    return !person.isEmpty() && person == personKey();
}

QByteArray GroupStore::identitySeed() const
{
    return readPrivate(m_settings, "identity/seed");
}

QByteArray GroupStore::identityKey() const
{
    return Ed25519::publicKey(identitySeed());
}

QList<Member> GroupStore::members() const
{
    QList<Member> list;
    const QJsonArray arr = readArray(m_settings, key("group/members"));
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        if (isValidOnion(o["o"].toString()))
            list.append({o["o"].toString(), o["n"].toString()});
    }
    return list;
}

void GroupStore::setMembers(const QList<Member> &list)
{
    QJsonArray arr;
    for (const Member &m : list)
        arr.append(QJsonObject{{"o", m.onion}, {"n", m.nick}});
    writeArray(m_settings, key("group/members"), arr);
}

bool GroupStore::mergeMember(const QString &onion, const QString &nick, const QString &ownOnion)
{
    if (!isValidOnion(onion) || onion == ownOnion)
        return false;
    const QString name = Protocol::cleanNick(nick);
    QList<Member> list = members();
    for (Member &m : list) {
        if (m.onion == onion) {
            if (!name.isEmpty() && name != m.nick) {
                m.nick = name;
                setMembers(list);
            }
            return false;
        }
    }
    if (list.size() >= MaxMembers)
        return false; // protège contre une liste de membres gonflée artificiellement
    list.append({onion, name});
    setMembers(list);
    return true;
}

bool GroupStore::isMember(const QString &onion) const
{
    const QList<Member> list = members();
    return std::any_of(list.cbegin(), list.cend(), [&](const Member &m) { return m.onion == onion; });
}

QString GroupStore::nickOf(const QString &onion) const
{
    for (const Member &m : members())
        if (m.onion == onion)
            return m.nick;
    return {};
}

QByteArray GroupStore::pinnedKey(const QString &onion) const
{
    return Protocol::fromB64(readObject(m_settings, "keyring").value(onion));
}

bool GroupStore::isKeyConfirmed(const QString &onion) const
{
    return readObject(m_settings, "keyringConfirmed").contains(onion);
}

bool GroupStore::makeRoomForProposedKey(const QSet<QString> &keep)
{
    QJsonObject seen = readObject(m_settings, key("firstSeen"));
    const QJsonObject confirmed = readObject(m_settings, "keyringConfirmed");
    int proposed = 0;
    QString latest;
    qint64 latestAt = -1;
    for (auto it = seen.constBegin(); it != seen.constEnd(); ++it) {
        if (confirmed.contains(it.key()))
            continue;
        ++proposed;
        const qint64 at = Protocol::jsonInteger(it.value());
        if (at >= latestAt && !keep.contains(it.key()) && !isVerified(it.key()) && !isMyDevice(it.key())) {
            latest = it.key();
            latestAt = at;
        }
    }
    if (proposed < MaxProposedKeys)
        return true;
    if (latest.isEmpty())
        return false;
    seen.remove(latest);
    writeObject(m_settings, key("firstSeen"), seen);
    // Le trousseau est commun : la clé n'est oubliée que si aucune autre conversation ne connaît ce membre
    QStringList others{QString()};
    for (const QString &id : m_settings.value("conversations/order").toStringList())
        others << "conversations/" + id + '/';
    for (const QString &prefix : std::as_const(others))
        if (prefix != m_prefix && readObject(m_settings, prefix + "firstSeen").contains(latest))
            return true;
    for (const char *section : {"keyring", "boundSince", "leaveBound"}) {
        QJsonObject o = readObject(m_settings, QLatin1String(section));
        if (o.contains(latest)) {
            o.remove(latest);
            writeObject(m_settings, QLatin1String(section), o);
        }
    }
    m_settings.remove(onionKey("devices", latest));
    m_settings.remove(onionKey("avatars", latest));
    return true;
}

GroupStore::Pin GroupStore::pinKey(const QString &onion, const QByteArray &pub, qint64 nowMs, bool confirmed)
{
    if (pub.size() != 32 || !isValidOnion(onion))
        return Pin::Refused;
    const QByteArray known = pinnedKey(onion);
    Pin result = Pin::Pinned;
    if (!known.isEmpty() && known != pub) {
        // Seule une clé confirmée remplace une clé proposée (jamais une clé confirmée ou vérifiée de vive voix)
        if (!confirmed || isKeyConfirmed(onion) || isVerified(onion))
            return Pin::Refused;
        result = Pin::Replaced;
        // Vérifiés avec la fausse clé : oubliés
        m_settings.remove(onionKey("devices", onion));
        m_settings.remove(onionKey("avatars", onion));
    }
    if (known != pub) {
        QJsonObject ring = readObject(m_settings, "keyring");
        ring.insert(onion, Protocol::toB64(pub));
        writeObject(m_settings, "keyring", ring);
    }
    if (confirmed && !isKeyConfirmed(onion)) {
        QJsonObject ok = readObject(m_settings, "keyringConfirmed");
        ok.insert(onion, true);
        writeObject(m_settings, "keyringConfirmed", ok);
    }
    // Première rencontre dans cette conversation (la clé peut être connue par une autre). Invitation avec
    // partage d'historique en cours : le nouveau venu reçoit les 30 derniers jours
    QJsonObject seen = readObject(m_settings, key("firstSeen"));
    if (!seen.contains(onion)) {
        seen.insert(onion, shareHistoryUntil() > nowMs ? 0.0 : double(nowMs));
        writeObject(m_settings, key("firstSeen"), seen);
    }
    return result;
}

QByteArray GroupStore::ownAvatar() const
{
    return Protocol::fromB64(QString::fromLatin1(readPrivate(m_settings, "avatar/image")));
}

qint64 GroupStore::ownAvatarTime() const
{
    return m_settings.value("avatar/ts").toLongLong();
}

bool GroupStore::hideNotificationText() const
{
    return m_settings.value("notify/hideText").toBool();
}

qint64 GroupStore::hideNotificationTextTime() const
{
    return m_settings.value("notify/hideTextTime").toLongLong();
}

void GroupStore::setHideNotificationText(bool hide, qint64 timestampMs)
{
    m_settings.setValue("notify/hideText", hide);
    m_settings.setValue("notify/hideTextTime", timestampMs > 0 ? timestampMs : QDateTime::currentMSecsSinceEpoch());
}

void GroupStore::setOwnAvatar(const QByteArray &jpeg, qint64 timestampMs)
{
    if (jpeg.isEmpty())
        m_settings.remove("avatar/image");
    else
        writePrivate(m_settings, "avatar/image", Protocol::toB64(jpeg).toLatin1());
    m_settings.setValue("avatar/ts", timestampMs);
}

QJsonObject GroupStore::avatarRecord(const QString &onion) const
{
    return isValidOnion(onion) ? readObject(m_settings, onionKey("avatars", onion)) : QJsonObject();
}

void GroupStore::setAvatarRecord(const QString &onion, const QJsonObject &record)
{
    if (isValidOnion(onion))
        writeObject(m_settings, onionKey("avatars", onion), record);
}

bool GroupStore::isVerified(const QString &onion) const
{
    if (const QByteArray person = personOf(onion); !person.isEmpty())
        return readObject(m_settings, "verifiedPersons").contains(Protocol::toB64(person));
    const QByteArray key = pinnedKey(onion);
    return !key.isEmpty() && Protocol::fromB64(readObject(m_settings, "verified").value(onion)) == key;
}

void GroupStore::setVerified(const QString &onion, bool verified)
{
    if (const QByteArray person = personOf(onion); !person.isEmpty()) {
        QJsonObject p = readObject(m_settings, "verifiedPersons");
        if (verified)
            p.insert(Protocol::toB64(person), true);
        else
            p.remove(Protocol::toB64(person));
        writeObject(m_settings, "verifiedPersons", p);
        return;
    }
    QJsonObject v = readObject(m_settings, "verified");
    if (verified && !pinnedKey(onion).isEmpty())
        v.insert(onion, Protocol::toB64(pinnedKey(onion))); // la clé vérifiée, pas seulement le membre
    else
        v.remove(onion);
    writeObject(m_settings, "verified", v);
}

qint64 GroupStore::boundSince(const QString &onion) const
{
    return Protocol::jsonInteger(readObject(m_settings, "boundSince").value(onion));
}

void GroupStore::noteBound(const QString &onion, qint64 nowMs)
{
    if (!isValidOnion(onion) || boundSince(onion) > 0)
        return;
    QJsonObject since = readObject(m_settings, "boundSince");
    since.insert(onion, double(nowMs));
    writeObject(m_settings, "boundSince", since);
}

bool GroupStore::isLeaveBound(const QString &onion) const
{
    return readObject(m_settings, "leaveBound").contains(onion);
}

void GroupStore::noteLeaveBound(const QString &onion)
{
    if (!isValidOnion(onion) || isLeaveBound(onion))
        return;
    QJsonObject bound = readObject(m_settings, "leaveBound");
    bound.insert(onion, true);
    writeObject(m_settings, "leaveBound", bound);
}

qint64 GroupStore::firstSeen(const QString &onion) const
{
    return Protocol::jsonInteger(readObject(m_settings, key("firstSeen")).value(onion));
}

void GroupStore::shareHistoryWith(const QString &onion)
{
    if (!isValidOnion(onion))
        return;
    QJsonObject seen = readObject(m_settings, key("firstSeen"));
    seen.insert(onion, 0.0);
    writeObject(m_settings, key("firstSeen"), seen);
}

QStringList GroupStore::promotedDevices() const
{
    return readList(m_settings, key("group/promotedDevices"));
}

void GroupStore::setPromotedDevices(const QStringList &onions)
{
    writeList(m_settings, key("group/promotedDevices"), onions);
}

QJsonObject GroupStore::syncedConversations() const
{
    return readObject(m_settings, "self/conversations");
}

void GroupStore::setSyncedConversations(const QJsonObject &records)
{
    writeObject(m_settings, "self/conversations", records);
}

qint64 GroupStore::shareHistoryUntil() const
{
    return m_settings.value(key("group/shareHistoryUntil")).toLongLong();
}

void GroupStore::setShareHistoryUntil(qint64 ms)
{
    if (ms > 0)
        m_settings.setValue(key("group/shareHistoryUntil"), ms);
    else
        m_settings.remove(key("group/shareHistoryUntil"));
}

qint64 GroupStore::clearedBefore() const
{
    return m_settings.value(key("history/clearedBefore")).toLongLong();
}

void GroupStore::setClearedBefore(qint64 ms)
{
    m_settings.setValue(key("history/clearedBefore"), ms);
}

namespace {

// Messages lus encore retenus, du plus récent au plus ancien (cf. GroupStore::readMessages)
QStringList recentRead(const QJsonObject &read, qint64 nowMs)
{
    QList<QPair<qint64, QString>> recent;
    const qint64 oldest = nowMs - qint64(GroupStore::ReadMessagesDays) * 24 * 3600 * 1000;
    for (auto it = read.constBegin(); it != read.constEnd(); ++it) {
        const qint64 ts = Protocol::jsonInteger(it.value());
        if (ts >= oldest)
            recent.append({ts, it.key()});
    }
    std::sort(recent.begin(), recent.end(), [](const auto &x, const auto &y) {
        return x.first != y.first ? x.first > y.first : x.second < y.second;
    });
    QStringList out;
    for (int i = 0; i < recent.size() && i < GroupStore::MaxReadMessages; ++i)
        out << recent.at(i).second;
    return out;
}

} // namespace

QStringList GroupStore::readMessages(qint64 nowMs) const
{
    return recentRead(readObject(m_settings, key("read")), nowMs);
}

bool GroupStore::isRead(const QString &id) const
{
    return !id.isEmpty() && readObject(m_settings, key("read")).contains(id);
}

QStringList GroupStore::addReadMessages(const QStringList &ids, qint64 nowMs)
{
    QJsonObject read = readObject(m_settings, key("read"));
    QStringList added;
    for (const QString &id : ids)
        if (!id.isEmpty() && id.size() <= Protocol::Message::MaxIdLength && !read.contains(id) && !added.contains(id)) {
            added << id;
            read.insert(id, double(nowMs));
        }
    if (added.isEmpty())
        return added;
    QJsonObject kept; // les plus récents seulement
    for (const QString &id : recentRead(read, nowMs))
        kept.insert(id, read.value(id));
    writeObject(m_settings, key("read"), kept);
    return added;
}

QStringList GroupStore::unreadMessages() const
{
    QStringList out;
    for (const QJsonValue &v : readArray(m_settings, key("unread")))
        out << v.toString();
    return out;
}

void GroupStore::setUnreadMessages(const QStringList &ids)
{
    if (ids.isEmpty()) {
        m_settings.remove(key("unread"));
        return;
    }
    QJsonArray kept;
    for (int i = qMax(0, int(ids.size()) - MaxUnreadMessages); i < ids.size(); ++i)
        kept.append(ids.at(i));
    writeArray(m_settings, key("unread"), kept);
}

QString GroupStore::name() const
{
    return QString::fromUtf8(readPrivate(m_settings, key("name")));
}

void GroupStore::setName(const QString &name)
{
    if (name.trimmed().isEmpty())
        m_settings.remove(key("name"));
    else
        writePrivate(m_settings, key("name"), name.trimmed().left(Governance::MaxNameLength).toUtf8());
}

QString GroupStore::notifyMode() const
{
    return m_settings.value(key("notify/mode"), m_settings.value("notify/mode")).toString();
}

QString GroupStore::draft() const
{
    return QString::fromUtf8(readPrivate(m_settings, key("draft")));
}

qint64 GroupStore::draftTime() const
{
    return m_settings.value(key("draftTime")).toLongLong();
}

void GroupStore::setDraft(const QString &text, qint64 timestampMs)
{
    if (text.isEmpty())
        m_settings.remove(key("draft"));
    else
        writePrivate(m_settings, key("draft"), text.toUtf8());
    m_settings.setValue(key("draftTime"), timestampMs);
}

QByteArray GroupStore::gameState(const QString &name) const
{
    return readPrivate(m_settings, key("game/" + name));
}

void GroupStore::setGameState(const QString &name, const QByteArray &value)
{
    if (value.isEmpty())
        m_settings.remove(key("game/" + name));
    else
        writePrivate(m_settings, key("game/" + name), value);
}

QString GroupStore::ownNotifyMode() const
{
    return m_settings.value(key("notify/mode")).toString();
}

qint64 GroupStore::notifyModeTime() const
{
    return m_settings.value(key("notify/modeTime")).toLongLong();
}

void GroupStore::setNotifyMode(const QString &mode, qint64 timestampMs)
{
    m_settings.setValue(key("notify/mode"), mode);
    m_settings.setValue(key("notify/modeTime"), timestampMs ? timestampMs : QDateTime::currentMSecsSinceEpoch());
}

QJsonObject GroupStore::nameRecord() const
{
    return readObject(m_settings, key("group/nameRecord"));
}

void GroupStore::setNameRecord(const QJsonObject &record)
{
    writeObject(m_settings, key("group/nameRecord"), record);
}

QJsonObject GroupStore::conversationAvatarRecord() const
{
    return readObject(m_settings, key("group/avatarRecord"));
}

void GroupStore::setConversationAvatarRecord(const QJsonObject &record)
{
    writeObject(m_settings, key("group/avatarRecord"), record);
}
