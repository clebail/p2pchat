#include "groupnode.h"
#include "filestore.h"
#include "groupstore.h"
#include "conversations.h"
#include "crypto.h"
#include "protocol.h"
#include "keystore.h"
#include "person.h"
#include "vault.h"

#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

namespace {

// Trousseau factice : garde la clé en mémoire, ou simule un trousseau absent ou qui refuse
class FakeStore : public KeyStore
{
public:
    QByteArray key;
    bool present = false;
    Status loadStatus = Ok;  // si différent de Ok et NotFound : imposé
    Status saveStatus = Ok;
    bool forgetOnSave = false; // le trousseau dit avoir gardé la clé, mais ne l'a pas fait
    int saves = 0;

    Status load(QByteArray &out, QString *error) override
    {
        if (loadStatus != Ok) {
            if (error)
                *error = "trousseau verrouillé";
            return loadStatus;
        }
        if (!present)
            return NotFound;
        out = key;
        return Ok;
    }

    Status save(const QByteArray &k, QString *error) override
    {
        ++saves;
        if (saveStatus != Ok) {
            if (error)
                *error = "écriture refusée";
            return saveStatus;
        }
        if (!forgetOnSave) {
            key = k;
            present = true;
        }
        return Ok;
    }
};

} // namespace

// Coffre de la configuration : clé du trousseau créée, retrouvée, perdue ; secrets de GroupStore chiffrés
class TestVault : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;
    int m_counter = 0;
    QString m_path;

    std::unique_ptr<QSettings> settings() { return std::make_unique<QSettings>(m_path, QSettings::IniFormat); }

    Vault::Status open(QSettings &s, KeyStore *store, QString *error = nullptr)
    {
        return Vault::open(s, store, &GroupStore::sealPrivate, error);
    }

    // Texte brut du fichier de configuration
    QByteArray rawFile()
    {
        QFile f(m_path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }

private slots:
    void init()
    {
        QVERIFY(m_dir.isValid());
        m_path = m_dir.filePath(QString("s%1.ini").arg(++m_counter));
    }

    void cleanup() { Vault::close(); }

    void firstLaunchCreatesKeyAndSealsSecrets()
    {
        FakeStore store;
        auto s = settings();
        {
            GroupStore g(*s); // avant le coffre : en clair
            g.ensureIdentity();
            g.setSecret("secret du groupe");
        }
        const QByteArray seed = GroupStore(*s).identitySeed();
        QCOMPARE(seed.size(), 32);
        s->sync();
        QVERIFY(rawFile().contains("secret du groupe"));

        QCOMPARE(open(*s, &store), Vault::Ready);
        QCOMPARE(store.key.size(), 32);
        QVERIFY(Vault::current());
        QVERIFY(s->value("vault/enabled").toBool());
        // Plus rien en clair dans le fichier, et tout se relit
        QVERIFY(!rawFile().contains("secret du groupe"));
        QVERIFY(Vault::isSealed(s->value("group/secret")));
        QVERIFY(Vault::isSealed(s->value("identity/seed")));
        QVERIFY(Vault::isSealed(s->value("identity/person")));
        GroupStore g(*s);
        QCOMPARE(g.secret(), QByteArray("secret du groupe"));
        QCOMPARE(g.identitySeed(), seed);
    }

    void secondLaunchReusesKey()
    {
        FakeStore store;
        {
            auto s = settings();
            QCOMPARE(open(*s, &store), Vault::Ready);
            GroupStore(*s, "c1").setSecret("secret c1");
        }
        Vault::close();
        auto s = settings();
        QCOMPARE(open(*s, &store), Vault::Ready);
        QCOMPARE(store.saves, 1); // pas de nouvelle clé
        QCOMPARE(GroupStore(*s, "c1").secret(), QByteArray("secret c1"));
        QVERIFY(Vault::isSealed(s->value("conversations/c1/group/secret")));
    }

    void previousSecretsAreSealed()
    {
        FakeStore store;
        auto s = settings();
        QCOMPARE(open(*s, &store), Vault::Ready);
        GroupStore g(*s, "c1");
        g.setSecret("s1");
        g.retireSecret("s1", 1000);
        g.setSecret("s2");
        s->sync();
        QVERIFY(Vault::isSealed(s->value("conversations/c1/group/previousSecrets")));
        QVERIFY(!rawFile().contains("\"k\""));
        QCOMPARE(g.acceptedSecrets(500), QList<QByteArray>({"s2", "s1"}));
    }

    void noKeyStoreKeepsPlainText()
    {
        FakeStore store;
        store.loadStatus = KeyStore::Unavailable;
        auto s = settings();
        GroupStore(*s).setSecret("en clair");
        QString error;
        QCOMPARE(open(*s, &store, &error), Vault::Unavailable);
        QVERIFY(!error.isEmpty());
        QVERIFY(!Vault::current());
        QVERIFY(!s->value("vault/enabled").toBool());
        QCOMPARE(GroupStore(*s).secret(), QByteArray("en clair"));
        QCOMPARE(open(*s, nullptr), Vault::Unavailable); // compilé sans trousseau
    }

    void keyStoreThatForgetsIsUnavailable()
    {
        FakeStore store;
        store.forgetOnSave = true;
        auto s = settings();
        QCOMPARE(open(*s, &store), Vault::Unavailable);
        QVERIFY(!s->value("vault/enabled").toBool());
        store.forgetOnSave = false;
        store.saveStatus = KeyStore::Failed;
        QCOMPARE(open(*s, &store), Vault::Unavailable);
    }

    void lostKeyLocksWithoutTouchingSecrets()
    {
        FakeStore store;
        QByteArray sealedSeed;
        {
            auto s = settings();
            QCOMPARE(open(*s, &store), Vault::Ready);
            GroupStore(*s).ensureIdentity();
            sealedSeed = s->value("identity/seed").toByteArray();
        }
        Vault::close();
        // Clé effacée du trousseau, trousseau verrouillé, puis autre clé : rien n'est lisible
        for (int variant = 0; variant < 3; ++variant) {
            FakeStore other;
            if (variant == 0)
                other.present = false;
            if (variant == 1)
                other.loadStatus = KeyStore::Failed;
            if (variant == 2) {
                other.present = true;
                other.key = QByteArray(32, 'x');
            }
            auto s = settings();
            QString error;
            QCOMPARE(open(*s, &other, &error), Vault::Locked);
            QVERIFY(!error.isEmpty());
            QVERIFY(!Vault::current());
            QCOMPARE(other.saves, 0); // aucune nouvelle clé
            GroupStore g(*s);
            QVERIFY(g.identitySeed().isEmpty());
            g.ensureIdentity(); // ne remplace pas une graine chiffrée
            QCOMPARE(s->value("identity/seed").toByteArray(), sealedSeed);
        }
        // La bonne clé revient : tout se relit
        auto s = settings();
        QCOMPARE(open(*s, &store), Vault::Ready);
        QCOMPARE(GroupStore(*s).identitySeed().size(), 32);
    }

    void tamperedValueIsRejected()
    {
        FakeStore store;
        auto s = settings();
        QCOMPARE(open(*s, &store), Vault::Ready);
        GroupStore(*s).setSecret("secret");
        // Un octet du chiffré modifié (pas un caractère du base64 : certains bits n'y comptent pas)
        const QString sealed = s->value("group/secret").toString();
        const int prefix = sealed.lastIndexOf(':') + 1;
        QByteArray bytes = QByteArray::fromBase64(sealed.mid(prefix).toLatin1());
        bytes[bytes.size() / 2] = char(bytes.at(bytes.size() / 2) ^ 0x01);
        s->setValue("group/secret", sealed.left(prefix) + QString::fromLatin1(bytes.toBase64()));
        QVERIFY(GroupStore(*s).secret().isEmpty());
    }

    // Une valeur chiffrée est liée au nom de sa clé : recopiée ailleurs, elle n'est plus lisible
    void valueMovedElsewhereIsRejected()
    {
        FakeStore store;
        auto s = settings();
        QCOMPARE(open(*s, &store), Vault::Ready);
        GroupStore(*s, "c1").setSecret("secret c1");
        GroupStore(*s, "c2").setSecret("secret c2");
        GroupStore(*s).setNickname("Alice");
        QVERIFY(s->value("conversations/c1/group/secret").toString().startsWith("sealed:v2:"));
        s->setValue("conversations/c2/group/secret", s->value("conversations/c1/group/secret"));
        QVERIFY(GroupStore(*s, "c2").secret().isEmpty());
        s->setValue("nickname", s->value("conversations/c1/group/secret"));
        QVERIFY(GroupStore(*s).nickname().isEmpty());
        QCOMPARE(GroupStore(*s, "c1").secret(), QByteArray("secret c1"));
    }

    // Valeurs d'avant (« sealed:v1: », sans lien au nom) : rechiffrées à l'ouverture, puis plus acceptées
    void legacyValuesAreBoundOnOpen()
    {
        FakeStore store;
        store.key = Crypto::randomBytes(32);
        store.present = true;
        const QByteArray configKey = Crypto::deriveKey(store.key, "config");
        auto legacy = [&](const QByteArray &plain) {
            return QString("sealed:v1:") + QString::fromLatin1(Crypto::seal(configKey, plain).toBase64());
        };
        const QString oldSecret = legacy("ancien secret");
        {
            auto s = settings();
            s->setValue("vault/enabled", true);
            s->setValue("vault/check", legacy("p2pchat-vault"));
            s->setValue("conversations/c1/group/secret", oldSecret);
            s->setValue("conversations/c1/group/members", legacy(QString(R"([{"o":"%1.onion","n":"X"}])").arg(QString(56, 'x')).toUtf8()));
        }
        auto s = settings();
        QCOMPARE(open(*s, &store), Vault::Ready);
        QVERIFY(s->value("vault/bound").toBool());
        for (const QString &key : QStringList{"vault/check", "conversations/c1/group/secret", "conversations/c1/group/members"})
            QVERIFY2(s->value(key).toString().startsWith("sealed:v2:"), qPrintable(key));
        QCOMPARE(GroupStore(*s, "c1").secret(), QByteArray("ancien secret"));
        QCOMPARE(GroupStore(*s, "c1").members().size(), 1);

        // Une ancienne copie remise en place : refusée, et au lancement suivant aussi
        s->setValue("conversations/c1/group/secret", oldSecret);
        QVERIFY(GroupStore(*s, "c1").secret().isEmpty());
        s->sync();
        Vault::close();
        auto again = settings();
        QCOMPARE(open(*again, &store), Vault::Ready);
        QVERIFY(GroupStore(*again, "c1").secret().isEmpty());
    }

    // Déplacée par une migration (première conversation, ancien contact) : rechiffrée sous son nouveau nom
    void migratedValuesStayReadable()
    {
        FakeStore store;
        auto s = settings();
        QCOMPARE(open(*s, &store), Vault::Ready);
        GroupStore::writePrivate(*s, "contact/secret", "secret du contact");
        GroupStore::writePrivate(*s, "group/records", "[]");
        Conversations conversations(*s, m_dir.filePath(QString("donnees%1").arg(m_counter)));
        const QString id = conversations.migrate();
        QVERIFY(!id.isEmpty());
        QCOMPARE(GroupStore(*s, id).secret(), QByteArray("secret du contact"));
        QCOMPARE(GroupStore::readPrivate(*s, "conversations/" + id + "/group/records"), QByteArray("[]"));
        QVERIFY(!s->contains("contact/secret") && !s->contains("group/secret"));
    }

    void derivedKeysDiffer()
    {
        FakeStore store;
        auto s = settings();
        QCOMPARE(open(*s, &store), Vault::Ready);
        const Vault *v = Vault::current();
        QCOMPARE(v->key("history").size(), 32);
        QVERIFY(v->key("history") != v->key("files"));
        QCOMPARE(v->key("history"), v->key("history"));
    }

    void privateKeys()
    {
        for (const char *k : {"identity/seed", "identity/person", "group/secret", "contact/secret", "nickname",
                              "avatar/image", "keyring", "verified", "verifiedPersons", "self/conversations", "spelling/words", "tor/key",
                              "devices/x.onion", "avatars/x.onion", "unlinked/x.onion", "unlinkedAbsent", "firstSeen", "name",
                              "conversations/abc/group/secret", "conversations/abc/group/previousSecrets",
                              "conversations/abc/group/members", "conversations/abc/group/records",
                              "conversations/abc/group/nameRecord", "conversations/abc/group/avatarRecord",
                              "conversations/abc/group/departed", "conversations/abc/firstSeen",
                              "conversations/abc/name", "conversations/abc/draft", "keyringConfirmed", "identity/certificate", "boundSince", "leaveBound",
                              "conversations/abc/group/promotedDevices", "conversations/abc/group/expectedId",
                              "conversations/abc/read", "conversations/abc/unread"})
            QVERIFY2(GroupStore::isPrivateKey(k), k);
        for (const char *k : {"identity/personSince", "nicknameTime", "avatar/ts", "language", "vault/check",
                              "conversations/order", "conversations/abc/group/founder",
                              "conversations/abc/notify/mode", "conversations/abc/history/clearedBefore"})
            QVERIFY2(!GroupStore::isPrivateKey(k), k);
    }

    void metadataIsSealed()
    {
        const QString a = QString(56, 'a') + ".onion";
        auto s = settings();
        {
            GroupStore g(*s, "c1"); // avant le coffre : en clair, puis migré
            g.setNickname("Pseudonyme");
            g.setMembers({{a, "Alice Martin"}});
        }
        FakeStore store;
        QCOMPARE(open(*s, &store), Vault::Ready);
        GroupStore g(*s, "c1");
        g.setName("Projet secret");
        g.pinKey(a, QByteArray(32, 'p'), 1000);
        g.setOwnAvatar("JPEG", 1);
        s->sync();
        const QByteArray raw = rawFile();
        for (const char *text : {"Pseudonyme", "Alice Martin", "Projet secret"})
            QVERIFY2(!raw.contains(text), text);
        QCOMPARE(g.nickname(), QString("Pseudonyme"));
        QCOMPARE(g.members().size(), 1);
        QCOMPARE(g.nickOf(a), QString("Alice Martin"));
        QCOMPARE(g.name(), QString("Projet secret"));
        QCOMPARE(g.pinnedKey(a), QByteArray(32, 'p'));
        QCOMPARE(g.ownAvatar(), QByteArray("JPEG"));
    }

    void remainingMetadataIsSealed()
    {
        const QString d = QString(56, 'd') + ".onion";
        auto s = settings();
        {
            GroupStore g(*s, "c1"); // avant le coffre : en clair, puis migré
            g.setPromotedDevices({d});
            g.setExpectedGroupId(QString(64, 'e'));
            s->sync();
            QVERIFY(rawFile().contains(d.left(20).toLatin1()));
        }
        FakeStore store;
        QCOMPARE(open(*s, &store), Vault::Ready);
        s->sync();
        QByteArray raw = rawFile();
        QVERIFY(!raw.contains(d.left(20).toLatin1()));
        QVERIFY(!raw.contains(QByteArray(64, 'e')));
        GroupStore g(*s, "c1");
        QCOMPARE(g.promotedDevices(), QStringList({d}));
        QCOMPARE(g.expectedGroupId(), QString(64, 'e'));
        g.setPromotedDevices({d, QString(56, 'f') + ".onion"});
        QCOMPARE(g.promotedDevices().size(), 2);
    }

    void personalWordsAreSealed()
    {
        auto s = settings();
        {
            // avant le coffre : liste en clair, comme les versions précédentes
            GroupStore::setPersonalWords(*s, {"Kyxar"});
            QCOMPARE(GroupStore::personalWords(*s), QStringList({"Kyxar"}));
            GroupStore::setPersonalWords(*s, {"Kyxar", "Corentinou"});
            s->sync();
            QVERIFY(rawFile().contains("Corentinou"));
        }
        FakeStore store;
        QCOMPARE(open(*s, &store), Vault::Ready);
        QCOMPARE(GroupStore::personalWords(*s), QStringList({"Kyxar", "Corentinou"}));
        GroupStore::setPersonalWords(*s, {"Kyxar", "Corentinou", "Onionnet"});
        s->sync();
        const QByteArray raw = rawFile();
        for (const char *word : {"Kyxar", "Corentinou", "Onionnet"})
            QVERIFY2(!raw.contains(word), word);
        QCOMPARE(GroupStore::personalWords(*s), QStringList({"Kyxar", "Corentinou", "Onionnet"}));
    }

    void onionNamesAreHidden()
    {
        const QString d = QString(56, 'd') + ".onion", b = QString(56, 'b') + ".onion";
        auto s = settings();
        {
            GroupStore g(*s); // avant le coffre : adresses en clair dans les noms de clés, puis migrées
            g.ensureIdentity();
            g.setCertificate(d, Person::createCertificate(g.personSeed(), Ed25519::generateSeed(), d, 1000));
            g.setAvatarRecord(b, {{"o", b}, {"ts", 1}});
            s->sync();
            QVERIFY(rawFile().contains(d.left(20).toLatin1()));
        }
        FakeStore store;
        QCOMPARE(open(*s, &store), Vault::Ready);
        GroupStore g(*s);
        g.setRevocation(b, {{"o", b}});
        s->sync();
        const QByteArray raw = rawFile();
        QVERIFY(!raw.contains(d.left(20).toLatin1()));
        QVERIFY(!raw.contains(b.left(20).toLatin1()));
        QVERIFY(g.isMyDevice(d));
        QCOMPARE(g.myDevices(), QStringList({d}));
        QCOMPARE(g.avatarRecord(b).value("ts").toInt(), 1);
        QCOMPARE(g.revocation(b).value("o").toString(), b);
        QVERIFY(g.certificate(b).isEmpty());
        QCOMPARE(Vault::current()->hideName(d), Vault::current()->hideName(d));
        QVERIFY(Vault::current()->hideName(d) != Vault::current()->hideName(b));
    }

    void historyIsSealedOnLoad()
    {
        auto s = settings();
        GroupStore g(*s, "c1");
        g.ensureIdentity();
        g.setNickname("Moi");
        const QString onion = QString(56, 'm') + ".onion";
        const QJsonObject msg = Protocol::Message::create(g.identitySeed(), onion, "Moi", "texte confidentiel", 1000);
        const QString path = m_dir.filePath(QString("h%1.jsonl").arg(m_counter));
        {
            QFile f(path); // historique d'avant le coffre
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(History::toLine(msg, true));
        }
        FakeStore store;
        QCOMPARE(open(*s, &store), Vault::Ready);
        {
            GroupNode node(g, path);
            QList<GroupNode::Trust> added;
            connect(&node, &GroupNode::messageAdded, this,
                    [&added](const QJsonObject &, bool, GroupNode::Trust trust) { added << trust; });
            node.loadHistory();
            QCOMPARE(added, QList<GroupNode::Trust>{GroupNode::Trust::Verified});
        }
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray contents = f.readAll();
        QVERIFY(!contents.contains("confidentiel"));
        QVERIFY(contents.startsWith('~'));
        QCOMPARE(contents.count('\n'), 1);
        QCOMPARE(History::parse(contents, 0, Vault::current()->key("history")).size(), 1);
#ifndef Q_OS_WIN
        // Sous Windows, Qt ne fait que simuler ces droits Unix (cf. tst_filestore)
        QCOMPARE(QFileInfo(path).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFileDevice::Permissions());
#endif
    }

    void legacyFilesAreSealedInTheBackground()
    {
        auto s = settings();
        GroupStore g(*s, "c1");
        const QString path = m_dir.filePath(QString("h%1.jsonl").arg(m_counter));
        const QString filesDir = m_dir.filePath(QString("f%1").arg(m_counter));
        const QByteArray content = Crypto::randomBytes(3 * Files::ChunkBytes);
        const QString source = m_dir.filePath(QString("source%1.bin").arg(m_counter));
        {
            QFile f(source);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(content);
        }
        QString id;
        {
            Files::FileStore before(filesDir); // d'avant le coffre
            id = before.import(source)->id();
        }
        FakeStore store;
        QCOMPARE(open(*s, &store), Vault::Ready);
        GroupNode node(g, path);
        node.setFilesDir(filesDir);
        QVERIFY(node.files().has(id)); // lisible pendant le chiffrement
        QTRY_VERIFY(node.files().legacyFiles().isEmpty());
        QVERIFY(!QFile::exists(filesDir + "/" + id));
        const QString out = m_dir.filePath(QString("out%1.bin").arg(m_counter));
        QVERIFY(node.files().exportTo(id, out));
        QFile f(out);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), content);
    }
};

QTEST_GUILESS_MAIN(TestVault)
#include "tst_vault.moc"
