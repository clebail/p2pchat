#include "groupstore.h"
#include "keystore.h"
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
        return Vault::open(s, store, &GroupStore::sealSecrets, error);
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
        QString sealed = s->value("group/secret").toString();
        sealed[sealed.size() - 3] = sealed.at(sealed.size() - 3) == 'A' ? 'B' : 'A';
        s->setValue("group/secret", sealed);
        QVERIFY(GroupStore(*s).secret().isEmpty());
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

    void secretKeys()
    {
        QVERIFY(GroupStore::isSecretKey("identity/seed"));
        QVERIFY(GroupStore::isSecretKey("identity/person"));
        QVERIFY(GroupStore::isSecretKey("group/secret"));
        QVERIFY(GroupStore::isSecretKey("contact/secret"));
        QVERIFY(GroupStore::isSecretKey("conversations/abc/group/secret"));
        QVERIFY(GroupStore::isSecretKey("conversations/abc/group/previousSecrets"));
        QVERIFY(!GroupStore::isSecretKey("identity/personSince"));
        QVERIFY(!GroupStore::isSecretKey("conversations/abc/group/records"));
        QVERIFY(!GroupStore::isSecretKey("nickname"));
    }
};

QTEST_GUILESS_MAIN(TestVault)
#include "tst_vault.moc"
