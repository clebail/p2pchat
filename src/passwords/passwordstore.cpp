#include "passwordstore.h"

#include "crypto.h"
#include "protocol.h"

#include <algorithm>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

namespace Passwords {

namespace {

constexpr qint64 MaxAheadMs = 24 * 3600 * 1000; // une date plus d'un jour en avance est refusée
constexpr int MaxIdLength = 128;
constexpr int InventoryEnvelopes = 900; // par inventaire : 160 octets environ chacune
constexpr int MaxEnvelopeBytes = 32 + 12 + 32 + 16 + 64; // clé éphémère, nonce, clé, tag (et de la marge)

bool isId(const QString &s)
{
    if (s.size() != 16)
        return false;
    for (const QChar c : s)
        if (!((c >= QLatin1Char('0') && c <= QLatin1Char('9')) || (c >= QLatin1Char('a') && c <= QLatin1Char('f'))))
            return false;
    return true;
}

QString newId()
{
    return QString::fromLatin1(Crypto::randomBytes(8).toHex());
}

QByteArray num(qint64 n)
{
    return QByteArray::number(n);
}

QString hash16(const QByteArray &b)
{
    return QString::fromLatin1(QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex().left(16));
}

QByteArray masterAad()
{
    return QByteArrayLiteral("p2pchat-pw-master-v1");
}

QByteArray deviceSigned(const QString &onion, const QByteArray &pub, qint64 ts)
{
    return Crypto::pack({"p2pchat-pw-device-v1", onion.toUtf8(), pub, num(ts)});
}

QByteArray envelopeAad(const QString &vault, const QString &keyId, int generation, qint64 created, const QString &to)
{
    return Crypto::pack({"p2pchat-pw-key-v1", vault.toUtf8(), keyId.toLatin1(), num(generation), num(created),
                         to.toUtf8()});
}

QByteArray envelopeSigned(const QString &vault, const QString &keyId, int generation, qint64 created,
                          const QString &to, const QByteArray &pub, const QByteArray &sealed, const QString &by)
{
    return Crypto::pack({"p2pchat-pw-grant-v1", vault.toUtf8(), keyId.toLatin1(), num(generation), num(created),
                         to.toUtf8(), pub, sealed, by.toUtf8()});
}

QByteArray entryAad(const QString &vault, const QString &id)
{
    return Crypto::pack({"p2pchat-pw-entry-v1", vault.toUtf8(), id.toLatin1()});
}

QByteArray recordSigned(const QString &vault, const QString &id, qint64 ts, const QString &keyId,
                        const QByteArray &sealed, const QString &author)
{
    return Crypto::pack({"p2pchat-pw-record-v1", vault.toUtf8(), id.toLatin1(), num(ts), keyId.toLatin1(), sealed,
                         author.toUtf8()});
}

void wipe(QByteArray &b)
{
    b.fill('\0');
    b.clear();
}

int jsonSize(const QJsonObject &o)
{
    return int(QJsonDocument(o).toJson(QJsonDocument::Compact).size());
}

// Ce qu'on garde et fait suivre : les seuls champs signés (cf. Protocol::canonical)
enum class Kind { Device, Envelope, Entry };
QJsonObject canonical(const QJsonObject &o, Kind kind)
{
    switch (kind) {
    case Kind::Device:
        return Protocol::canonical(o, {"d", "ts"}, {"k", "s"});
    case Kind::Envelope:
        return Protocol::canonical(o, {"v", "i", "g", "c", "to", "by"}, {"pk", "e", "s"});
    case Kind::Entry:
        break;
    }
    return Protocol::canonical(o, {"v", "i", "ts", "k", "a"}, {"d", "s"});
}

} // namespace

// Lots d'au plus MaxBatchBytes (estimés enregistrement par enregistrement)
static QList<QJsonObject> split(const QJsonArray &dv, const QJsonArray &kv, const QJsonArray &en)
{
    QList<QJsonObject> out;
    QJsonObject current;
    int size = 0;
    const auto add = [&](const char *kind, const QJsonValue &v) {
        const int n = jsonSize(v.toObject()) + 1;
        if (size + n > MaxBatchBytes && size > 0) {
            out << current;
            current = {};
            size = 0;
        }
        QJsonArray a = current.value(QLatin1String(kind)).toArray();
        a.append(v);
        current.insert(QLatin1String(kind), a);
        size += n;
    };
    for (const QJsonValue &v : dv)
        add("dv", v);
    for (const QJsonValue &v : kv)
        add("kv", v);
    for (const QJsonValue &v : en)
        add("en", v);
    if (size > 0)
        out << current;
    return out;
}

Store::Store(const QString &path, Directory &directory, int logN, QObject *parent)
    : QObject(parent), m_path(path), m_dir(directory), m_logN(logN)
{
    load();
}

Store::~Store()
{
    lock();
}

qint64 Store::now() const
{
    return m_clock ? m_clock() : QDateTime::currentMSecsSinceEpoch();
}

// ---------------------------------------------------------------- Fichier

void Store::load()
{
    QFile f(m_path);
    if (!f.open(QIODevice::ReadOnly))
        return;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    if (root.value("format").toInt() != 1)
        return;
    const QJsonObject me = root.value("device").toObject();
    m_devicePublic = Protocol::fromB64(me.value("pub"));
    m_wrappedPrivate = Protocol::fromB64(me.value("wrapped"));
    m_salt = Protocol::fromB64(me.value("salt"));
    m_wrapLogN = me.value("n").toInt(DefaultLogN);
    m_wrapR = me.value("r").toInt(8);
    m_wrapP = me.value("p").toInt(1);
    if (m_devicePublic.size() != 32 || m_wrappedPrivate.isEmpty() || m_salt.isEmpty()) {
        m_devicePublic.clear();
        m_wrappedPrivate.clear();
        m_salt.clear();
    }
    // Notre propre fichier, mais il a pu être modifié (sauvegarde, dossier synchronisé) : ce que nous avons signé
    // est vérifié ici, le reste à l'usage (cf. trusted, openEnvelopes ; un poste délié depuis n'a plus de clé connue)
    const QString self = m_dir.ownDevice();
    for (const QJsonValue &v : root.value("dv").toArray()) {
        const QJsonObject o = v.toObject();
        Device d{o.value("d").toString(), Protocol::fromB64(o.value("k")), Protocol::jsonInteger(o.value("ts")), o};
        if (!d.onion.isEmpty() && d.pub.size() == 32 && (d.onion != self || trusted(d)))
            m_devices.insert(d.onion, d);
    }
    for (const QJsonValue &v : root.value("kv").toArray()) {
        const QJsonObject o = v.toObject();
        Envelope e{o.value("v").toString(), o.value("i").toString(), o.value("to").toString(),
                   o.value("by").toString(), o.value("g").toInt(), Protocol::jsonInteger(o.value("c")),
                   Protocol::fromB64(o.value("pk")), Protocol::fromB64(o.value("e")), o};
        if (e.vault.isEmpty() || !isId(e.keyId) || e.to.isEmpty()
            || (e.by == self
                && !Ed25519::verify(signerKey(self), envelopeSigned(e.vault, e.keyId, e.generation, e.created, e.to,
                                                                  e.pub, e.sealed, e.by),
                                    Protocol::fromB64(o.value("s")))))
            continue;
        m_envelopes.insert(envelopeId(e.vault, e.keyId, e.to), e);
        const QString k = e.vault + "/" + e.keyId;
        if (!m_keyInfo.contains(k))
            m_keyInfo.insert(k, {e.generation, e.created});
    }
    for (const QJsonValue &v : root.value("en").toArray()) {
        const QJsonObject o = v.toObject();
        Record r{o.value("v").toString(), o.value("i").toString(), o.value("k").toString(), o.value("a").toString(),
                 Protocol::jsonInteger(o.value("ts")), Protocol::fromB64(o.value("d")), o};
        if (!r.vault.isEmpty() && isId(r.id))
            m_records[r.vault].insert(r.id, r);
    }
}

bool Store::save()
{
    QJsonArray dv, kv, en;
    for (const Device &d : std::as_const(m_devices))
        dv.append(d.record);
    for (const Envelope &e : std::as_const(m_envelopes))
        kv.append(e.record);
    for (const auto &vault : std::as_const(m_records))
        for (const Record &r : vault)
            en.append(r.record);
    QJsonObject root{{"format", 1}, {"dv", dv}, {"kv", kv}, {"en", en}};
    if (!m_devicePublic.isEmpty())
        root.insert("device", QJsonObject{{"pub", Protocol::toB64(m_devicePublic)},
                                          {"wrapped", Protocol::toB64(m_wrappedPrivate)},
                                          {"salt", Protocol::toB64(m_salt)},
                                          {"n", m_wrapLogN},
                                          {"r", m_wrapR},
                                          {"p", m_wrapP}});
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile f(m_path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    return f.commit();
}

// ---------------------------------------------------------------- Mot de passe maître

bool Store::hasMasterPassword() const
{
    return !m_devicePublic.isEmpty();
}

bool Store::setMasterPassword(const QString &password)
{
    if (password.isEmpty())
        return false;
    QByteArray priv = X25519::generatePrivate();
    const QByteArray pub = X25519::publicKey(priv);
    const QByteArray salt = Crypto::randomBytes(16);
    QByteArray kek = Crypto::scrypt(password.toUtf8(), salt, m_logN, 8, 1);
    const QByteArray wrapped = kek.isEmpty() ? QByteArray() : Crypto::seal(kek, priv, masterAad());
    wipe(kek);
    if (pub.isEmpty() || wrapped.isEmpty()) {
        wipe(priv);
        return false;
    }
    lock();
    m_devicePublic = pub;
    m_wrappedPrivate = wrapped;
    m_salt = salt;
    m_wrapLogN = m_logN;
    m_wrapR = 8;
    m_wrapP = 1;
    m_devicePrivate = priv;
    wipe(priv);
    save();
    maintain(); // nouvelle clé annoncée : nos autres postes nous remettent les clés de coffre
    emit changed();
    return true;
}

bool Store::unlock(const QString &password)
{
    if (!hasMasterPassword())
        return false;
    QByteArray kek = Crypto::scrypt(password.toUtf8(), m_salt, m_wrapLogN, m_wrapR, m_wrapP);
    QByteArray priv;
    const bool ok = !kek.isEmpty() && Crypto::open(kek, m_wrappedPrivate, priv, masterAad()) && priv.size() == 32
                    && X25519::publicKey(priv) == m_devicePublic;
    wipe(kek);
    if (!ok) {
        wipe(priv);
        return false;
    }
    m_devicePrivate = priv;
    wipe(priv);
    maintain();
    emit changed();
    return true;
}

bool Store::changeMasterPassword(const QString &current, const QString &replacement)
{
    if (replacement.isEmpty() || !hasMasterPassword())
        return false;
    QByteArray kek = Crypto::scrypt(current.toUtf8(), m_salt, m_wrapLogN, m_wrapR, m_wrapP);
    QByteArray priv;
    const bool ok = !kek.isEmpty() && Crypto::open(kek, m_wrappedPrivate, priv, masterAad()) && priv.size() == 32;
    wipe(kek);
    if (!ok)
        return false;
    const QByteArray salt = Crypto::randomBytes(16);
    kek = Crypto::scrypt(replacement.toUtf8(), salt, m_logN, 8, 1);
    const QByteArray wrapped = kek.isEmpty() ? QByteArray() : Crypto::seal(kek, priv, masterAad());
    wipe(kek);
    wipe(priv);
    if (wrapped.isEmpty())
        return false;
    m_wrappedPrivate = wrapped;
    m_salt = salt;
    m_wrapLogN = m_logN;
    m_wrapR = 8;
    m_wrapP = 1;
    return save();
}

void Store::lock()
{
    const bool was = isUnlocked();
    wipe(m_devicePrivate);
    for (QByteArray &k : m_keys)
        k.fill('\0');
    m_keys.clear();
    m_readOnlyKeys.clear();
    if (was)
        emit changed();
}

// ---------------------------------------------------------------- Entrées

bool Store::canRead(const QString &vault) const
{
    return isUnlocked() && !writingKey(vault).isEmpty();
}

bool Store::decrypt(const Record &r, Entry &e) const
{
    const QByteArray key = m_keys.value(r.vault + "/" + r.keyId);
    QByteArray plain;
    if (key.isEmpty() || r.sealed.isEmpty() || !Crypto::open(key, r.sealed, plain, entryAad(r.vault, r.id)))
        return false;
    const QJsonObject o = QJsonDocument::fromJson(plain).object();
    wipe(plain);
    e.id = r.id;
    e.title = o.value("t").toString();
    e.url = o.value("u").toString();
    e.login = o.value("l").toString();
    e.password = o.value("p").toString();
    e.notes = o.value("n").toString();
    e.editedBy = o.value("by").toString();
    e.editedAt = Protocol::jsonInteger(o.value("at"));
    e.savedBy = r.author;
    return true;
}

QList<Entry> Store::entries(const QString &vault) const
{
    QList<Entry> out;
    if (!isUnlocked())
        return out;
    for (const Record &r : m_records.value(vault)) {
        Entry e;
        if (decrypt(r, e))
            out << e;
    }
    std::sort(out.begin(), out.end(), [](const Entry &a, const Entry &b) {
        const int c = QString::localeAwareCompare(a.title.toLower(), b.title.toLower());
        return c != 0 ? c < 0 : a.id < b.id;
    });
    return out;
}

int Store::unreadable(const QString &vault) const
{
    int n = 0;
    for (const Record &r : m_records.value(vault)) {
        Entry e;
        if (!r.sealed.isEmpty() && !decrypt(r, e))
            ++n;
    }
    return n;
}

QJsonObject Store::sealRecord(const QString &vault, const QString &id, qint64 ts, const QString &keyId,
                              const QByteArray &plain)
{
    QByteArray sealed;
    if (!plain.isEmpty()) {
        sealed = Crypto::seal(m_keys.value(vault + "/" + keyId), plain, entryAad(vault, id));
        if (sealed.isEmpty())
            return {};
    }
    const QString me = m_dir.ownDevice();
    const QByteArray sig = Ed25519::sign(m_dir.ownSigningSeed(), recordSigned(vault, id, ts, keyId, sealed, me));
    if (sig.isEmpty())
        return {};
    return {{"v", vault}, {"i", id}, {"ts", double(ts)}, {"k", keyId}, {"d", Protocol::toB64(sealed)},
            {"a", me}, {"s", Protocol::toB64(sig)}};
}

QJsonObject Store::prepare(const QString &vault, const QString &keyId, Entry &entry)
{
    const bool fresh = entry.id.isEmpty();
    if (fresh)
        entry.id = newId();
    else if (!isId(entry.id))
        return {};
    entry.title = entry.title.left(200);
    entry.url = entry.url.left(2000);
    entry.login = entry.login.left(500);
    entry.password = entry.password.left(1000);
    entry.notes = entry.notes.left(10000);
    entry.editedBy = m_dir.ownDevice();
    entry.editedAt = now();
    const qint64 ts = std::max(entry.editedAt, m_records.value(vault).value(entry.id).ts + 1);
    QByteArray plain = QJsonDocument(QJsonObject{{"t", entry.title},
                                                 {"u", entry.url},
                                                 {"l", entry.login},
                                                 {"p", entry.password},
                                                 {"n", entry.notes},
                                                 {"by", entry.editedBy},
                                                 {"at", double(entry.editedAt)}})
                           .toJson(QJsonDocument::Compact);
    const QJsonObject record = sealRecord(vault, entry.id, ts, keyId, plain);
    wipe(plain);
    if (record.isEmpty() || !acceptRecord(record))
        return {};
    return record;
}

bool Store::put(const QString &vault, Entry &entry)
{
    QList<Entry> one{entry};
    if (putAll(vault, one) != 1)
        return false;
    entry = one.first();
    return true;
}

int Store::putAll(const QString &vault, QList<Entry> &entries)
{
    const QString keyId = writingKey(vault);
    if (!isUnlocked() || keyId.isEmpty() || !m_dir.vaults().contains(vault) || m_dir.ownDevice().isEmpty())
        return 0;
    QJsonArray records;
    for (Entry &e : entries) {
        const QJsonObject record = prepare(vault, keyId, e);
        if (!record.isEmpty())
            records.append(record);
    }
    if (records.isEmpty())
        return 0;
    save();
    publish({}, {}, records);
    emit changed();
    return int(records.size());
}

bool Store::remove(const QString &vault, const QString &id)
{
    const QString keyId = writingKey(vault);
    if (!isUnlocked() || keyId.isEmpty() || !m_records.value(vault).contains(id))
        return false;
    const qint64 ts = std::max(now(), m_records.value(vault).value(id).ts + 1);
    const QJsonObject record = sealRecord(vault, id, ts, keyId, {});
    if (record.isEmpty() || !acceptRecord(record))
        return false;
    save();
    publish({}, {}, QJsonArray{record});
    emit changed();
    return true;
}

bool Store::move(const QString &from, const QString &to, const QString &id)
{
    if (from == to || writingKey(to).isEmpty())
        return false;
    Entry entry;
    bool found = false;
    for (const Entry &e : entries(from))
        if (e.id == id) {
            entry = e;
            found = true;
        }
    if (!found)
        return false;
    entry.id.clear(); // une nouvelle entrée là-bas
    return put(to, entry) && remove(from, id);
}

// ---------------------------------------------------------------- Coffres

bool Store::exists(const QString &vault) const
{
    return !referenceKey(vault).isEmpty();
}

QStringList Store::existingVaults() const
{
    QStringList out;
    for (const QString &vault : m_dir.vaults())
        if (exists(vault) && !out.contains(vault))
            out << vault;
    return out;
}

bool Store::createVault(const QString &vault)
{
    if (!isUnlocked() || vault == personal() || !m_dir.vaults().contains(vault) || exists(vault))
        return false;
    QJsonArray kv;
    if (!createKey(vault, 1, kv))
        return false;
    save();
    publish({}, kv, {});
    maintain(); // remise aux autres membres qui ont annoncé leur clé de poste
    emit changed();
    return true;
}

// ---------------------------------------------------------------- Clés

QString Store::envelopeId(const QString &vault, const QString &keyId, const QString &to)
{
    return vault + "/" + keyId + "/" + to;
}

QString Store::bestKey(const QString &vault, bool trustedOnly) const
{
    QString best;
    KeyInfo bestInfo;
    const QString prefix = vault + "/";
    for (auto it = m_keyInfo.cbegin(); it != m_keyInfo.cend(); ++it) {
        if (!it.key().startsWith(prefix)
            || (trustedOnly && (!m_keys.contains(it.key()) || m_readOnlyKeys.contains(it.key()))))
            continue;
        const QString id = it.key().mid(prefix.size());
        const KeyInfo &i = it.value();
        if (best.isEmpty() || i.generation > bestInfo.generation
            || (i.generation == bestInfo.generation
                && (i.created < bestInfo.created || (i.created == bestInfo.created && id < best)))) {
            best = id;
            bestInfo = i;
        }
    }
    return best;
}

int Store::highestGeneration(const QString &vault) const
{
    int highest = 0;
    const QString prefix = vault + "/";
    for (auto it = m_keyInfo.cbegin(); it != m_keyInfo.cend(); ++it)
        if (it.key().startsWith(prefix))
            highest = std::max(highest, it.value().generation);
    return highest;
}

QByteArray Store::signerKey(const QString &device) const
{
    return device == m_dir.ownDevice() ? Ed25519::publicKey(m_dir.ownSigningSeed()) : m_dir.signingKey(device);
}

bool Store::trusted(const Device &d) const
{
    const QByteArray signer = signerKey(d.onion);
    return !signer.isEmpty()
           && Ed25519::verify(signer, deviceSigned(d.onion, d.pub, d.ts), Protocol::fromB64(d.record.value("s")));
}

void Store::openEnvelopes()
{
    if (!isUnlocked())
        return;
    const QString me = m_dir.ownDevice();
    for (const Envelope &e : std::as_const(m_envelopes)) {
        const QString k = e.vault + "/" + e.keyId;
        if (e.to != me || e.pub != m_devicePublic || (m_keys.contains(k) && !m_readOnlyKeys.contains(k)))
            continue;
        // Signature fausse : jamais ouverte ; signataire inconnu (délié depuis) : pour lire seulement
        const QByteArray signer = signerKey(e.by);
        const bool known = !signer.isEmpty();
        if (known
            && !Ed25519::verify(signer,
                                envelopeSigned(e.vault, e.keyId, e.generation, e.created, e.to, e.pub, e.sealed, e.by),
                                Protocol::fromB64(e.record.value("s"))))
            continue;
        QByteArray key;
        if (X25519::openSealed(m_devicePrivate, e.sealed, key,
                               envelopeAad(e.vault, e.keyId, e.generation, e.created, e.to))
            && key.size() == 32) {
            m_keys.insert(k, key);
            if (known)
                m_readOnlyKeys.remove(k);
            else
                m_readOnlyKeys.insert(k);
        }
        wipe(key);
    }
}

bool Store::grant(const QString &vault, const QString &keyId, const QString &device, QJsonArray &out)
{
    const QByteArray key = m_keys.value(vault + "/" + keyId);
    const Device d = m_devices.value(device);
    const KeyInfo info = m_keyInfo.value(vault + "/" + keyId);
    if (key.isEmpty() || d.pub.size() != 32 || m_readOnlyKeys.contains(vault + "/" + keyId) || !trusted(d))
        return false;
    const QByteArray sealed =
        X25519::sealTo(d.pub, key, envelopeAad(vault, keyId, info.generation, info.created, device));
    const QString me = m_dir.ownDevice();
    const QByteArray sig = Ed25519::sign(
        m_dir.ownSigningSeed(), envelopeSigned(vault, keyId, info.generation, info.created, device, d.pub, sealed, me));
    if (sealed.isEmpty() || sig.isEmpty())
        return false;
    const QJsonObject record{{"v", vault},
                             {"i", keyId},
                             {"g", info.generation},
                             {"c", double(info.created)},
                             {"to", device},
                             {"pk", Protocol::toB64(d.pub)},
                             {"e", Protocol::toB64(sealed)},
                             {"by", me},
                             {"s", Protocol::toB64(sig)}};
    if (!acceptEnvelope(record))
        return false;
    out.append(record);
    return true;
}

bool Store::createKey(const QString &vault, int generation, QJsonArray &out)
{
    const QString keyId = newId();
    const QString k = vault + "/" + keyId;
    m_keyInfo.insert(k, {generation, now()});
    m_keys.insert(k, Crypto::randomBytes(32));
    if (grant(vault, keyId, m_dir.ownDevice(), out))
        return true;
    m_keyInfo.remove(k);
    m_keys.remove(k);
    return false;
}

QJsonObject Store::deviceRecord(const QByteArray &pub, qint64 ts) const
{
    const QString me = m_dir.ownDevice();
    const QByteArray sig = Ed25519::sign(m_dir.ownSigningSeed(), deviceSigned(me, pub, ts));
    return {{"d", me}, {"k", Protocol::toB64(pub)}, {"ts", double(ts)}, {"s", Protocol::toB64(sig)}};
}

void Store::maintain()
{
    if (!isUnlocked())
        return;
    QJsonArray dv, kv, en;
    const QString me = m_dir.ownDevice();
    // Notre clé de poste, annoncée (nouvelle, ou après un mot de passe maître oublié)
    if (m_devices.value(me).pub != m_devicePublic) {
        const QJsonObject record = deviceRecord(m_devicePublic, std::max(now(), m_devices.value(me).ts + 1));
        if (acceptDevice(record))
            dv.append(record);
    }
    openEnvelopes();
    for (const QString &vault : m_dir.vaults()) {
        QString ref = writingKey(vault);
        if (ref.isEmpty()) {
            bool readable = false; // des clés pour lire seulement : une nouvelle, sûre, pour la suite
            for (const QString &k : std::as_const(m_readOnlyKeys))
                readable = readable || k.startsWith(vault + "/");
            if (!readable) {
                if (!referenceKey(vault).isEmpty())
                    continue; // pas encore remise : un autre poste s'en chargera
                if (vault != personal())
                    continue; // les coffres partagés sont créés en les partageant
            }
            // Personne n'a encore de clé pour ce coffre (la nôtre), ou plus aucune sûre
            if (!createKey(vault, highestGeneration(vault) + 1, kv))
                continue;
            ref = writingKey(vault);
        }
        // Un poste qui l'avait n'y a plus droit (délié, membre parti ou exclu) : nouvelle clé, une génération de
        // plus que toutes celles connues ; ce qu'il a déjà reçu reste lu, la suite non. Celui qui l'a remise
        // l'avait aussi, même s'il n'a jamais dit l'avoir reçue
        bool revoked = false;
        for (const Envelope &e : std::as_const(m_envelopes))
            revoked = revoked || (e.vault == vault && e.keyId == ref
                                  && (!m_dir.allowed(vault, e.to) || !m_dir.allowed(vault, e.by)));
        if (revoked && createKey(vault, highestGeneration(vault) + 1, kv))
            ref = writingKey(vault);
        // Remise aux postes qui y ont droit et ne l'ont pas (ou pas pour leur clé actuelle)
        for (const Device &d : std::as_const(m_devices)) {
            if (!m_dir.allowed(vault, d.onion))
                continue;
            const Envelope e = m_envelopes.value(envelopeId(vault, ref, d.onion));
            if (e.pub != d.pub)
                grant(vault, ref, d.onion, kv);
        }
        // Entrées chiffrées avec une autre clé : rechiffrées avec la référence (un peu plus récentes, elles
        // l'emportent partout)
        const QList<Record> records = m_records.value(vault).values();
        for (const Record &r : records) {
            if (r.keyId == ref || !m_keys.contains(vault + "/" + r.keyId))
                continue;
            QByteArray plain;
            if (!r.sealed.isEmpty()
                && !Crypto::open(m_keys.value(vault + "/" + r.keyId), r.sealed, plain, entryAad(vault, r.id)))
                continue;
            const QJsonObject record = sealRecord(vault, r.id, r.ts + 1, ref, plain);
            wipe(plain);
            if (!record.isEmpty() && acceptRecord(record))
                en.append(record);
        }
    }
    if (dv.isEmpty() && kv.isEmpty() && en.isEmpty())
        return;
    save();
    publish(dv, kv, en);
    emit changed();
}

void Store::publish(const QJsonArray &dv, const QJsonArray &kv, const QJsonArray &en)
{
    for (const QJsonObject &batch : split(dv, kv, en))
        emit published(batch);
}

// ---------------------------------------------------------------- Vérification

bool Store::acceptDevice(const QJsonObject &o)
{
    const QString onion = o.value("d").toString();
    const QByteArray pub = Protocol::fromB64(o.value("k"));
    const qint64 ts = Protocol::jsonInteger(o.value("ts"));
    if (onion.isEmpty() || onion.size() > MaxIdLength || pub.size() != 32 || ts <= 0 || ts > now() + MaxAheadMs)
        return false;
    const QString me = m_dir.ownDevice();
    if (onion == me && pub != m_devicePublic)
        return false; // notre clé, c'est nous qui la disons
    bool relevant = false;
    for (const QString &vault : m_dir.vaults())
        relevant = relevant || m_dir.allowed(vault, onion);
    const QByteArray signer = onion == me ? Ed25519::publicKey(m_dir.ownSigningSeed()) : m_dir.signingKey(onion);
    if (!relevant || !Ed25519::verify(signer, deviceSigned(onion, pub, ts), Protocol::fromB64(o.value("s"))))
        return false;
    if (m_devices.contains(onion) && ts <= m_devices.value(onion).ts)
        return false;
    if (!m_devices.contains(onion) && m_devices.size() >= MaxDevices) {
        // Ceux qui n'ont plus droit à aucun coffre laissent la place
        const QStringList vaults = m_dir.vaults();
        for (auto it = m_devices.begin(); it != m_devices.end();) {
            const bool useful = std::any_of(vaults.cbegin(), vaults.cend(),
                                            [&](const QString &v) { return m_dir.allowed(v, it.key()); });
            it = useful ? std::next(it) : m_devices.erase(it);
        }
        // Nos propres postes passent toujours : les membres de conversations ne leur prennent pas leur place
        if (m_devices.size() >= MaxDevices && !m_dir.allowed(personal(), onion))
            return false;
    }
    m_devices.insert(onion, {onion, pub, ts, canonical(o, Kind::Device)});
    return true;
}

bool Store::acceptEnvelope(const QJsonObject &o)
{
    const QString vault = o.value("v").toString(), keyId = o.value("i").toString(), to = o.value("to").toString(),
                  by = o.value("by").toString();
    const int generation = o.value("g").toInt();
    const qint64 created = Protocol::jsonInteger(o.value("c"));
    const QByteArray pub = Protocol::fromB64(o.value("pk")), sealed = Protocol::fromB64(o.value("e"));
    if (!m_dir.vaults().contains(vault) || !isId(keyId) || generation < 1 || generation > 1000000 || created <= 0
        || created > now() + MaxAheadMs || pub.size() != 32 || sealed.isEmpty() || sealed.size() > MaxEnvelopeBytes
        || !m_dir.allowed(vault, to) || !m_dir.allowed(vault, by))
        return false;
    const QString me = m_dir.ownDevice();
    const QByteArray signer = by == me ? Ed25519::publicKey(m_dir.ownSigningSeed()) : m_dir.signingKey(by);
    if (!Ed25519::verify(signer, envelopeSigned(vault, keyId, generation, created, to, pub, sealed, by),
                         Protocol::fromB64(o.value("s"))))
        return false;
    const QString k = vault + "/" + keyId;
    if (m_keyInfo.contains(k)
        && (m_keyInfo.value(k).generation != generation || m_keyInfo.value(k).created != created))
        return false; // une même clé ne change pas de génération ni de date
    const int highest = highestGeneration(vault);
    if (!m_keyInfo.contains(k) && highest > 0 && generation > highest + 1)
        return false; // pas de saut : sinon un membre la pousserait au plafond, et plus aucun changement ne passerait
    const QString id = envelopeId(vault, keyId, to);
    if (m_envelopes.contains(id)) {
        // Remplacée seulement par celle qui va avec la clé actuelle du poste
        const QByteArray current = m_devices.value(to).pub;
        if (m_envelopes.value(id).pub == current || pub != current)
            return false;
    } else if (!makeRoomForEnvelope(vault, by, generation)) {
        return false;
    }
    m_keyInfo.insert(k, {generation, created});
    m_envelopes.insert(id, {vault, keyId, to, by, generation, created, pub, sealed, canonical(o, Kind::Envelope)});
    return true;
}

bool Store::makeRoomForEnvelope(const QString &vault, const QString &by, int generation)
{
    // Pleine pour ce signataire dans ce coffre : sa plus ancienne génération part, si plus aucune entrée n'en dépend
    QSet<QString> used{writingKey(vault)};
    QStringList theirs;
    for (auto it = m_envelopes.cbegin(); it != m_envelopes.cend(); ++it)
        if (it->vault == vault && it->by == by)
            theirs << it.key();
    if (theirs.size() < MaxEnvelopesPerSigner)
        return true;
    for (const Record &r : m_records.value(vault))
        if (!r.sealed.isEmpty())
            used.insert(r.keyId);
    QString oldest;
    for (const QString &id : std::as_const(theirs)) {
        const Envelope &e = m_envelopes[id];
        if (!used.contains(e.keyId) && e.generation < generation
            && (oldest.isEmpty() || e.generation < m_envelopes[oldest].generation))
            oldest = id;
    }
    if (oldest.isEmpty())
        return by == m_dir.ownDevice(); // les nôtres passent toujours : une clé à changer l'est
    m_envelopes.remove(oldest);
    return true;
}

bool Store::makeRoomForRecord(const QString &vault, const QString &id, qint64 ts, const QByteArray &sealed)
{
    const QMap<QString, Record> &records = m_records[vault];
    qint64 bytes = sealed.size();
    int live = 0;
    QString oldest; // entrée effacée depuis le plus longtemps
    for (auto it = records.cbegin(); it != records.cend(); ++it) {
        if (it.key() == id)
            continue;
        bytes += it->sealed.size();
        live += it->sealed.isEmpty() ? 0 : 1;
        if (it->sealed.isEmpty() && (oldest.isEmpty() || it->ts < records[oldest].ts))
            oldest = it.key();
    }
    // Effacer, ou remplacer par moins gros, passe toujours
    const bool known = records.contains(id);
    if (!sealed.isEmpty() && bytes > MaxVaultBytes && (!known || sealed.size() > records[id].sealed.size()))
        return false;
    if (known ? !sealed.isEmpty() && records[id].sealed.isEmpty() && live >= MaxEntries
              : !sealed.isEmpty() && live >= MaxEntries)
        return false;
    if (known || records.size() < MaxRecords)
        return true;
    if (oldest.isEmpty() || (sealed.isEmpty() && records[oldest].ts >= ts))
        return false;
    m_records[vault].remove(oldest);
    return true;
}

bool Store::newer(qint64 ts, const QByteArray &sealed, qint64 otherTs, const QByteArray &otherSealed)
{
    if (ts != otherTs)
        return ts > otherTs;
    return hash16(sealed) > hash16(otherSealed); // même date : tous les postes gardent le même
}

bool Store::acceptRecord(const QJsonObject &o)
{
    const QString vault = o.value("v").toString(), id = o.value("i").toString(), keyId = o.value("k").toString(),
                  author = o.value("a").toString();
    const qint64 ts = Protocol::jsonInteger(o.value("ts"));
    const QByteArray sealed = Protocol::fromB64(o.value("d"));
    if (!m_dir.vaults().contains(vault) || !isId(id) || !isId(keyId) || ts <= 0 || ts > now() + MaxAheadMs
        || sealed.size() > MaxSealedBytes || !m_dir.allowed(vault, author))
        return false;
    const QString me = m_dir.ownDevice();
    const QByteArray signer = author == me ? Ed25519::publicKey(m_dir.ownSigningSeed()) : m_dir.signingKey(author);
    if (!Ed25519::verify(signer, recordSigned(vault, id, ts, keyId, sealed, author), Protocol::fromB64(o.value("s"))))
        return false;
    if (const auto known = m_records[vault].constFind(id);
        known != m_records[vault].cend() && !newer(ts, sealed, known->ts, known->sealed))
        return false;
    if (!makeRoomForRecord(vault, id, ts, sealed))
        return false;
    m_records[vault].insert(id, {vault, id, keyId, author, ts, sealed, canonical(o, Kind::Entry)});
    return true;
}

// ---------------------------------------------------------------- Synchronisation

QString Store::version(const Record &r)
{
    return QString::number(r.ts) + "." + hash16(r.sealed);
}

QList<QJsonObject> Store::inventory(const QStringList &vaults) const
{
    const QStringList scope = vaults.isEmpty() ? m_dir.vaults() : vaults;
    QJsonObject dv, kv;
    for (const Device &d : m_devices) {
        bool relevant = false;
        for (const QString &vault : scope)
            relevant = relevant || m_dir.allowed(vault, d.onion);
        if (relevant)
            dv.insert(d.onion, double(d.ts));
    }
    for (auto it = m_envelopes.cbegin(); it != m_envelopes.cend(); ++it)
        if (scope.contains(it.value().vault))
            kv.insert(it.key(), hash16(it.value().pub));
    // En plusieurs inventaires au besoin (une trame fait 256 Ko au plus), chacun disant de quelle enveloppe à quelle
    // autre il va : celles-là seulement sont comparées. Les versions précédentes l'ignorent, et renvoient le reste
    QList<QJsonObject> out;
    const QStringList ids = kv.keys(); // triés, comme les comparera l'autre
    for (qsizetype i = 0; i == 0 || i < ids.size(); i += InventoryEnvelopes) {
        QJsonObject part;
        for (const QString &id : ids.mid(i, InventoryEnvelopes))
            part.insert(id, kv.value(id));
        QJsonObject inventory{{"dv", dv}, {"kv", part}};
        if (i > 0)
            inventory.insert("kf", ids.at(i));
        if (i + InventoryEnvelopes < ids.size())
            inventory.insert("kt", ids.at(i + InventoryEnvelopes)); // exclue
        out << inventory;
    }
    for (const QString &vault : scope) {
        if (!m_dir.vaults().contains(vault))
            continue;
        QJsonObject en;
        for (const Record &r : m_records.value(vault))
            en.insert(r.id, version(r));
        out << QJsonObject{{"v", vault}, {"en", en}};
    }
    return out;
}

bool Store::shareVault(const QString &device, const QString &peer, const QStringList &vaults) const
{
    for (const QString &vault : vaults.isEmpty() ? m_dir.vaults() : vaults)
        if (m_dir.allowed(vault, device) && m_dir.allowed(vault, peer))
            return true;
    return false;
}

QJsonObject Store::visibleTo(const QJsonObject &batch, const QString &peer, const QStringList &vaults) const
{
    QJsonArray dv, kv, en;
    for (const QJsonValue &v : batch.value("dv").toArray())
        if (shareVault(v.toObject().value("d").toString(), peer, vaults))
            dv.append(v);
    for (const char *kind : {"kv", "en"})
        for (const QJsonValue &v : batch.value(QLatin1String(kind)).toArray()) {
            const QString vault = v.toObject().value("v").toString();
            if ((vaults.isEmpty() || vaults.contains(vault)) && m_dir.allowed(vault, peer))
                (kind[0] == 'k' ? kv : en).append(v);
        }
    QJsonObject out;
    if (!dv.isEmpty())
        out.insert("dv", dv);
    if (!kv.isEmpty())
        out.insert("kv", kv);
    if (!en.isEmpty())
        out.insert("en", en);
    return out;
}

QList<QJsonObject> Store::answer(const QJsonObject &inventory, const QString &peer) const
{
    QJsonArray dv, kv, en;
    if (inventory.contains("dv")) {
        const QJsonObject theirs = inventory.value("dv").toObject();
        for (const Device &d : m_devices)
            if (Protocol::jsonInteger(theirs.value(d.onion)) < d.ts && shareVault(d.onion, peer, {}))
                dv.append(d.record);
        const QJsonObject theirKeys = inventory.value("kv").toObject();
        const QString from = inventory.value("kf").toString(), to = inventory.value("kt").toString();
        for (auto it = m_envelopes.cbegin(); it != m_envelopes.cend(); ++it) {
            const Envelope &e = it.value();
            if (!m_dir.allowed(e.vault, peer) || it.key() < from || (!to.isEmpty() && it.key() >= to))
                continue;
            const QString known = theirKeys.value(it.key()).toString();
            // Il n'en a pas, ou une autre, alors que la nôtre va avec la clé actuelle du poste
            if (known.isEmpty() || (known != hash16(e.pub) && e.pub == m_devices.value(e.to).pub))
                kv.append(e.record);
        }
    }
    const QString vault = inventory.value("v").toString();
    if (!vault.isEmpty() && m_dir.allowed(vault, peer)) {
        const QJsonObject theirs = inventory.value("en").toObject();
        for (const Record &r : m_records.value(vault)) {
            const QString known = theirs.value(r.id).toString();
            const int dot = known.indexOf('.');
            const qint64 ts = dot > 0 ? known.left(dot).toLongLong() : 0;
            const QString h = dot > 0 ? known.mid(dot + 1) : QString();
            if (known.isEmpty() || r.ts > ts || (r.ts == ts && hash16(r.sealed) > h))
                en.append(r.record);
        }
    }
    return split(dv, kv, en);
}

bool Store::merge(const QJsonObject &batch, QJsonObject *fresh)
{
    QJsonArray dv, kv, en;
    const QJsonArray devices = batch.value("dv").toArray(), envelopes = batch.value("kv").toArray(),
                     records = batch.value("en").toArray();
    for (int i = 0; i < devices.size() && i < MaxDevices; ++i)
        if (acceptDevice(devices.at(i).toObject()))
            dv.append(canonical(devices.at(i).toObject(), Kind::Device));
    // Dans l'ordre des générations : une génération n'est acceptée qu'après la précédente (cf. acceptEnvelope)
    QList<QJsonObject> sorted;
    for (int i = 0; i < envelopes.size() && i < MaxEnvelopes; ++i)
        sorted << envelopes.at(i).toObject();
    std::stable_sort(sorted.begin(), sorted.end(), [](const QJsonObject &x, const QJsonObject &y) {
        return x.value("g").toInt() < y.value("g").toInt();
    });
    for (const QJsonObject &o : std::as_const(sorted))
        if (acceptEnvelope(o))
            kv.append(canonical(o, Kind::Envelope));
    for (int i = 0; i < records.size() && i < MaxRecords; ++i)
        if (acceptRecord(records.at(i).toObject()))
            en.append(canonical(records.at(i).toObject(), Kind::Entry));
    if (fresh)
        *fresh = QJsonObject{{"dv", dv}, {"kv", kv}, {"en", en}};
    if (dv.isEmpty() && kv.isEmpty() && en.isEmpty())
        return false;
    save();
    emit changed();
    maintain(); // déverrouillé : clés reçues ouvertes, remises aux nouveaux postes, entrées rechiffrées
    return true;
}

} // namespace Passwords
