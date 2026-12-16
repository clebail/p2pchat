#include "crypto.h"
#include "passwordstore.h"
#include "passwordtools.h"
#include "protocol.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using Passwords::Entry;
using Passwords::Store;

// Coffres de mots de passe : plusieurs postes d'une même personne, échangeant comme le ferait Passwords::Sync
class TestPasswords : public QObject
{
    Q_OBJECT

private:
    using Groups = QMap<QString, QSet<QString>>; // conversation -> postes de ses membres
    struct World
    {
        QMap<QString, QByteArray> signingKeys; // poste -> clé Ed25519 (certificats connus)
        QMap<QString, QString> personOf;       // poste -> personne (ses postes liés)
        Groups groups;
    };

    class Dir : public Passwords::Directory
    {
    public:
        World *world = nullptr;
        Groups *view = nullptr; // les conversations telles que ce poste les voit (par défaut : le monde)
        QString onion;
        QByteArray seed;
        const Groups &groups() const { return view ? *view : world->groups; }
        QString ownDevice() const override { return onion; }
        QByteArray ownSigningSeed() const override { return seed; }
        QByteArray signingKey(const QString &device) const override { return world->signingKeys.value(device); }
        bool allowed(const QString &vault, const QString &device) const override
        {
            if (vault == Passwords::personal())
                return world->personOf.contains(device) && world->personOf.value(device) == world->personOf.value(onion);
            return groups().value(vault).contains(onion) && groups().value(vault).contains(device);
        }
        QStringList vaults() const override
        {
            QStringList out{Passwords::personal()};
            for (auto it = groups().cbegin(); it != groups().cend(); ++it)
                if (it.value().contains(onion))
                    out << it.key();
            return out;
        }
    };

    struct Device
    {
        Dir dir;
        std::unique_ptr<Store> store;
        QList<QJsonObject> outbox; // publié, pas encore remis
    };

    std::unique_ptr<QTemporaryDir> m_tmp;
    World m_world;
    std::map<char, std::unique_ptr<Device>> m_devices;
    qint64 m_now = 1'800'000'000'000;

    Device &device(char name, const QString &person = "moi")
    {
        auto &d = m_devices[name];
        if (d)
            return *d;
        d = std::make_unique<Device>();
        d->dir.world = &m_world;
        d->dir.onion = QString(56, QLatin1Char(name)) + ".onion";
        d->dir.seed = Ed25519::generateSeed();
        m_world.signingKeys.insert(d->dir.onion, Ed25519::publicKey(d->dir.seed));
        m_world.personOf.insert(d->dir.onion, person);
        open(*d);
        return *d;
    }

    QString pathOf(const Device &d) const { return m_tmp->filePath(d.dir.onion.left(1) + ".json"); }

    void open(Device &d)
    {
        d.store.reset();
        d.store = std::make_unique<Store>(pathOf(d), d.dir, 10);
        d.store->setClock([this] { return ++m_now; });
        Device *dp = &d;
        connect(d.store.get(), &Store::published, this, [dp](const QJsonObject &b) { dp->outbox << b; });
    }

    // Une rencontre, comme Passwords::Sync : inventaires échangés, ce qui manque envoyé, puis ce qui a été
    // publié entre-temps (chacun ne recevant que ce qu'il peut voir) ; jusqu'à ce que plus rien ne change. scope :
    // les coffres de la conversation par laquelle ils se rencontrent (vide : nos postes, tous les coffres)
    static void meet(Device &a, Device &b, const QStringList &scope = {})
    {
        for (int round = 0; round < 10; ++round) {
            bool changed = false;
            for (auto [from, to] : {std::pair<Device *, Device *>{&a, &b}, {&b, &a}})
                for (const QJsonObject &inv : to->store->inventory(scope))
                    for (const QJsonObject &batch : from->store->answer(inv, to->dir.onion)) {
                        const QJsonObject visible = from->store->visibleTo(batch, to->dir.onion, scope);
                        changed = (!visible.isEmpty() && to->store->merge(visible)) || changed;
                    }
            for (auto [from, to] : {std::pair<Device *, Device *>{&a, &b}, {&b, &a}}) {
                const QList<QJsonObject> out = std::exchange(from->outbox, {});
                for (const QJsonObject &batch : out) {
                    const QJsonObject visible = from->store->visibleTo(batch, to->dir.onion, scope);
                    changed = (!visible.isEmpty() && to->store->merge(visible)) || changed;
                }
            }
            if (!changed)
                return;
        }
        QFAIL("les deux postes ne convergent pas");
    }

    static Entry entry(const QString &title, const QString &password)
    {
        Entry e;
        e.title = title;
        e.url = "https://" + title.toLower() + ".example";
        e.login = "corentin";
        e.password = password;
        return e;
    }

    static QStringList titles(const Store &s, const QString &vault = Passwords::personal())
    {
        QStringList out;
        for (const Entry &e : s.entries(vault))
            out << e.title + "=" + e.password;
        return out;
    }

    // Un enregistrement d'entrée signé par dir, pour fabriquer des lots
    static QJsonObject signedRecord(const Dir &dir, const QString &id, qint64 ts, const QString &keyId,
                                    const QByteArray &sealed, const QString &vault = Passwords::personal())
    {
        const QByteArray sig = Ed25519::sign(
            dir.seed, Crypto::pack({"p2pchat-pw-record-v1", vault.toUtf8(), id.toLatin1(),
                                    QByteArray::number(ts), keyId.toLatin1(), sealed, dir.onion.toUtf8()}));
        return {{"v", vault}, {"i", id}, {"ts", double(ts)}, {"k", keyId}, {"d", Protocol::toB64(sealed)},
                {"a", dir.onion}, {"s", Protocol::toB64(sig)}};
    }

    // Une enveloppe de clé fabriquée : la clé key scellée pour pub, signée par la graine seed (au nom de by)
    static QJsonObject forgedEnvelope(const QString &vault, const QString &keyId, int generation, qint64 created,
                                      const QString &to, const QByteArray &pub, const QByteArray &key,
                                      const QString &by, const QByteArray &seed)
    {
        const QByteArray g = QByteArray::number(generation), c = QByteArray::number(created);
        const QByteArray sealed = X25519::sealTo(
            pub, key, Crypto::pack({"p2pchat-pw-key-v1", vault.toUtf8(), keyId.toLatin1(), g, c, to.toUtf8()}));
        const QByteArray sig = Ed25519::sign(seed, Crypto::pack({"p2pchat-pw-grant-v1", vault.toUtf8(), keyId.toLatin1(),
                                                                 g, c, to.toUtf8(), pub, sealed, by.toUtf8()}));
        return {{"v", vault},   {"i", keyId},   {"g", generation},
                {"c", double(created)}, {"to", to}, {"pk", Protocol::toB64(pub)},
                {"e", Protocol::toB64(sealed)}, {"by", by}, {"s", Protocol::toB64(sig)}};
    }

    QJsonObject fileOf(const Device &d) const
    {
        QFile f(pathOf(d));
        return f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object() : QJsonObject{};
    }

    void writeFile(const Device &d, const QJsonObject &root) const
    {
        QFile f(pathOf(d));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(root).toJson());
    }

    // L'enregistrement d'une entrée, tel que le poste l'enverrait à un des nôtres qui n'a rien
    QJsonObject recordOf(const Store &s, const QString &id, const QString &vault = Passwords::personal())
    {
        for (const QJsonObject &batch : s.answer({{"v", vault}, {"en", QJsonObject{}}}, s.ownDevice()))
            for (const QJsonValue &v : batch.value("en").toArray())
                if (v.toObject().value("i").toString() == id)
                    return v.toObject();
        return {};
    }

    // Coffre « g » créé par le premier, dont chacun a reçu la clé
    void sharedVault(const QList<Device *> &devices)
    {
        for (Device *d : devices)
            m_world.groups["g"].insert(d->dir.onion);
        for (Device *d : devices)
            QVERIFY(d->store->setMasterPassword("phrase"));
        QVERIFY(devices.first()->store->createVault("g"));
        for (Device *d : devices.mid(1))
            meet(*devices.first(), *d, {"g"});
        for (Device *d : devices)
            QVERIFY(d->store->canRead("g"));
    }

    QByteArray publicKeyOf(const Device &d) const
    {
        return Protocol::fromB64(fileOf(d).value("device").toObject().value("pub"));
    }

private slots:
    void init()
    {
        m_tmp = std::make_unique<QTemporaryDir>();
        QVERIFY(m_tmp->isValid());
    }

    void cleanup()
    {
        m_devices.clear();
        m_world = {};
    }

    void masterPasswordLocksTheVault()
    {
        Device &a = device('a');
        QVERIFY(!a.store->hasMasterPassword());
        QVERIFY(!a.store->unlock("n'importe"));
        QVERIFY(!a.store->setMasterPassword(""));
        QVERIFY(a.store->setMasterPassword("cheval agrafe"));
        QVERIFY(a.store->isUnlocked());
        QVERIFY(a.store->canRead(Passwords::personal())); // personne d'autre : notre clé de coffre
        Entry e = entry("Banque", "s3cr3t!");
        QVERIFY(a.store->put(Passwords::personal(), e));
        QCOMPARE(e.id.size(), 16);

        a.store->lock();
        QVERIFY(!a.store->isUnlocked());
        QVERIFY(a.store->entries(Passwords::personal()).isEmpty());
        Entry other = entry("Mail", "x");
        QVERIFY(!a.store->put(Passwords::personal(), other));
        QVERIFY(!a.store->unlock("cheval"));
        QVERIFY(a.store->unlock("cheval agrafe"));
        QCOMPARE(titles(*a.store), QStringList{"Banque=s3cr3t!"});

        // Relu depuis le fichier
        open(a);
        QVERIFY(a.store->hasMasterPassword());
        QVERIFY(!a.store->isUnlocked());
        QVERIFY(a.store->unlock("cheval agrafe"));
        QCOMPARE(titles(*a.store), QStringList{"Banque=s3cr3t!"});

        // Changé : l'ancien ne marche plus
        QVERIFY(!a.store->changeMasterPassword("faux", "nouveau"));
        QVERIFY(a.store->changeMasterPassword("cheval agrafe", "batterie correcte"));
        open(a);
        QVERIFY(!a.store->unlock("cheval agrafe"));
        QVERIFY(a.store->unlock("batterie correcte"));
        QCOMPARE(titles(*a.store), QStringList{"Banque=s3cr3t!"});
    }

    void entriesAreEditedAndRemoved()
    {
        Device &a = device('a');
        QVERIFY(a.store->setMasterPassword("mdp"));
        Entry bank = entry("Banque", "un"), mail = entry("Mail", "deux");
        QVERIFY(a.store->put(Passwords::personal(), bank));
        QVERIFY(a.store->put(Passwords::personal(), mail));
        QCOMPARE(titles(*a.store), (QStringList{"Banque=un", "Mail=deux"}));
        bank.password = "trois";
        QVERIFY(a.store->put(Passwords::personal(), bank));
        QCOMPARE(titles(*a.store), (QStringList{"Banque=trois", "Mail=deux"}));
        const Entry read = a.store->entries(Passwords::personal()).first();
        QCOMPARE(read.editedBy, a.dir.onion);
        QCOMPARE(read.savedBy, a.dir.onion);
        QVERIFY(read.editedAt > 0);
        QCOMPARE(read.url, QString("https://banque.example"));
        QVERIFY(a.store->remove(Passwords::personal(), mail.id));
        QCOMPARE(titles(*a.store), QStringList{"Banque=trois"});
        QVERIFY(!a.store->remove(Passwords::personal(), "0123456789abcdef"));
        Entry bad = entry("X", "y");
        bad.id = "pas un identifiant";
        QVERIFY(!a.store->put(Passwords::personal(), bad));
        QVERIFY(!a.store->put("autre coffre", bank));
        QCOMPARE(a.store->unreadable(Passwords::personal()), 0);
    }

    void nothingIsStoredInClear()
    {
        Device &a = device('a');
        QVERIFY(a.store->setMasterPassword("phrase de passe"));
        Entry e = entry("Coffre-fort-du-salon", "motdepasse-tres-secret");
        e.notes = "note-tres-secrete";
        QVERIFY(a.store->put(Passwords::personal(), e));
        QFile f(pathOf(a));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray contents = f.readAll();
        QVERIFY(!contents.isEmpty());
        for (const char *secret : {"Coffre-fort-du-salon", "motdepasse-tres-secret", "note-tres-secrete",
                                   "phrase de passe", "corentin"})
            QVERIFY2(!contents.contains(secret), secret);
#ifdef Q_OS_UNIX
        QCOMPARE(f.permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());
#endif
    }

    void devicesShareThePersonalVault()
    {
        Device &a = device('a'), &b = device('b');
        QVERIFY(a.store->setMasterPassword("le même"));
        Entry e = entry("Banque", "un");
        QVERIFY(a.store->put(Passwords::personal(), e));

        // B rencontre A avant d'avoir un mot de passe maître : il garde le coffre, sans pouvoir le lire
        meet(a, b);
        QVERIFY(!b.store->hasMasterPassword());
        QVERIFY(b.store->setMasterPassword("le même"));
        QVERIFY(!b.store->canRead(Passwords::personal())); // la clé du coffre existe déjà ailleurs : pas de nouvelle
        QVERIFY(b.store->entries(Passwords::personal()).isEmpty());
        QCOMPARE(b.store->unreadable(Passwords::personal()), 1);

        // A, déverrouillé, lui remet la clé à la rencontre suivante
        meet(a, b);
        QVERIFY(b.store->canRead(Passwords::personal()));
        QCOMPARE(titles(*b.store), QStringList{"Banque=un"});

        // Ajouté sur B, lu sur A
        Entry mail = entry("Mail", "deux");
        QVERIFY(b.store->put(Passwords::personal(), mail));
        meet(a, b);
        QCOMPARE(titles(*a.store), (QStringList{"Banque=un", "Mail=deux"}));
        QCOMPARE(a.store->entries(Passwords::personal()).last().editedBy, b.dir.onion);
    }

    void lockedDevicesStillSync()
    {
        Device &a = device('a'), &b = device('b'), &c = device('c');
        QVERIFY(a.store->setMasterPassword("a"));
        QVERIFY(b.store->setMasterPassword("b")); // chaque poste son mot de passe maître
        meet(a, b);
        meet(a, c);
        QVERIFY(c.store->setMasterPassword("c"));
        meet(a, c);
        QVERIFY(b.store->canRead(Passwords::personal()) || a.store->canRead(Passwords::personal()));

        // B verrouillé sert de relais entre A et C, sans rien pouvoir lire
        b.store->lock();
        Entry e = entry("Banque", "un");
        QVERIFY(a.store->put(Passwords::personal(), e));
        meet(a, b);
        meet(b, c);
        QCOMPARE(titles(*c.store), QStringList{"Banque=un"});
        QVERIFY(b.store->entries(Passwords::personal()).isEmpty());
        QVERIFY(b.store->unlock("b"));
        QCOMPARE(titles(*b.store), QStringList{"Banque=un"});
    }

    void concurrentKeysConverge()
    {
        // Deux postes créent chacun la clé du coffre avant de s'être vus, et y écrivent
        Device &a = device('a'), &b = device('b');
        QVERIFY(a.store->setMasterPassword("a"));
        Entry bank = entry("Banque", "un");
        QVERIFY(a.store->put(Passwords::personal(), bank));
        QVERIFY(b.store->setMasterPassword("b"));
        Entry mail = entry("Mail", "deux");
        QVERIFY(b.store->put(Passwords::personal(), mail));

        meet(a, b);
        // La clé de A, la plus ancienne, est la référence : remise à B, qui rechiffre son entrée avec elle
        QCOMPARE(titles(*a.store), (QStringList{"Banque=un", "Mail=deux"}));
        QCOMPARE(titles(*b.store), (QStringList{"Banque=un", "Mail=deux"}));
        QCOMPARE(a.store->unreadable(Passwords::personal()), 0);

        // Un troisième poste n'a besoin que de la clé de référence
        Device &c = device('c');
        meet(a, c);
        QVERIFY(c.store->setMasterPassword("c"));
        meet(a, c);
        QCOMPARE(titles(*c.store), (QStringList{"Banque=un", "Mail=deux"}));
    }

    void mostRecentChangeWins()
    {
        Device &a = device('a'), &b = device('b');
        QVERIFY(a.store->setMasterPassword("a"));
        meet(a, b);
        QVERIFY(b.store->setMasterPassword("b"));
        Entry e = entry("Banque", "un");
        QVERIFY(a.store->put(Passwords::personal(), e));
        meet(a, b);

        // Modifiée des deux côtés : la plus récente (B, l'horloge avance à chaque appel) l'emporte partout
        Entry onA = e, onB = e;
        onA.password = "par A";
        onB.password = "par B";
        QVERIFY(a.store->put(Passwords::personal(), onA));
        QVERIFY(b.store->put(Passwords::personal(), onB));
        meet(a, b);
        QCOMPARE(titles(*a.store), QStringList{"Banque=par B"});
        QCOMPARE(titles(*b.store), QStringList{"Banque=par B"});

        // Effacée sur A après coup : effacée partout ; une modification plus ancienne ne la ressuscite pas
        const QJsonObject older = recordOf(*b.store, e.id);
        QVERIFY(a.store->remove(Passwords::personal(), e.id));
        meet(a, b);
        QVERIFY(titles(*a.store).isEmpty());
        QVERIFY(titles(*b.store).isEmpty());
        QVERIFY(!b.store->merge({{"en", QJsonArray{older}}}));
        QVERIFY(titles(*b.store).isEmpty());
    }

    void secondMeetingSendsNothing()
    {
        Device &a = device('a'), &b = device('b');
        QVERIFY(a.store->setMasterPassword("a"));
        Entry e = entry("Banque", "un");
        QVERIFY(a.store->put(Passwords::personal(), e));
        meet(a, b);
        QVERIFY(b.store->setMasterPassword("b"));
        meet(a, b);
        for (auto [from, to] : {std::pair<Device *, Device *>{&a, &b}, {&b, &a}})
            for (const QJsonObject &inv : to->store->inventory())
                QVERIFY(from->store->answer(inv, to->dir.onion).isEmpty());
    }

    void forgedRecordsAreRefused()
    {
        Device &a = device('a'), &b = device('b');
        QVERIFY(a.store->setMasterPassword("a"));
        Entry e = entry("Banque", "un");
        QVERIFY(a.store->put(Passwords::personal(), e));
        meet(a, b);
        const QJsonObject genuine = recordOf(*a.store, e.id);
        const QString keyId = genuine.value("k").toString();
        const QByteArray sealed = Protocol::fromB64(genuine.value("d"));
        const qint64 later = qint64(genuine.value("ts").toDouble()) + 100;

        // Un poste qui n'est pas des nôtres (clé connue, mais pas de droit sur le coffre)
        Dir stranger;
        stranger.world = &m_world;
        stranger.onion = QString(56, QLatin1Char('x')) + ".onion";
        stranger.seed = Ed25519::generateSeed();
        m_world.signingKeys.insert(stranger.onion, Ed25519::publicKey(stranger.seed));
        QVERIFY(!b.store->merge({{"en", QJsonArray{signedRecord(stranger, e.id, later, keyId, {})}}}));

        // Un des nôtres, mais signature fausse, chiffré modifié, date trop en avance, identifiant invalide
        QJsonObject badSig = signedRecord(a.dir, e.id, later, keyId, {});
        badSig["ts"] = double(later + 1);
        QByteArray tampered = sealed;
        tampered[20] = char(tampered[20] ^ 1);
        QJsonObject swapped = signedRecord(a.dir, e.id, later, keyId, sealed);
        swapped["d"] = Protocol::toB64(tampered);
        const QJsonArray forged{badSig, swapped,
                                signedRecord(a.dir, e.id, m_now + 2LL * 24 * 3600 * 1000, keyId, {}),
                                signedRecord(a.dir, "pas-hexa-du-tout", later, keyId, {}),
                                signedRecord(a.dir, e.id, later, keyId, {}, "coffre inconnu")};
        QVERIFY(!b.store->merge({{"en", forged}}));
        QVERIFY(b.store->setMasterPassword("b"));
        meet(a, b);
        QCOMPARE(titles(*b.store), QStringList{"Banque=un"});

        // Signé par A, mais chiffré illisible (autre entrée) : gardé (le plus récent), jamais montré comme valide
        const QJsonObject moved = signedRecord(a.dir, "0123456789abcdef", later, keyId, sealed);
        QVERIFY(b.store->merge({{"en", QJsonArray{moved}}}));
        QCOMPARE(titles(*b.store), QStringList{"Banque=un"}); // lié à son identifiant : ne s'ouvre pas ailleurs
        QCOMPARE(b.store->unreadable(Passwords::personal()), 1);

        // Une enveloppe de clé signée par un étranger : refusée
        QJsonObject envelope{{"v", Passwords::personal()}, {"i", keyId}, {"g", 1}, {"c", double(m_now)},
                             {"to", b.dir.onion}, {"pk", Protocol::toB64(QByteArray(32, 'k'))},
                             {"e", Protocol::toB64(QByteArray(80, 'e'))}, {"by", stranger.onion},
                             {"s", Protocol::toB64(QByteArray(64, 's'))}};
        QVERIFY(!b.store->merge({{"kv", QJsonArray{envelope}}}));
    }

    void forgottenMasterPasswordIsRecovered()
    {
        Device &a = device('a'), &b = device('b');
        QVERIFY(a.store->setMasterPassword("a"));
        Entry e = entry("Banque", "un");
        QVERIFY(a.store->put(Passwords::personal(), e));
        meet(a, b);
        QVERIFY(b.store->setMasterPassword("oublié"));
        meet(a, b);
        QCOMPARE(titles(*b.store), QStringList{"Banque=un"});

        // B ne se souvient plus : nouveau mot de passe maître, nouvelle clé de poste ; A la lui remet de nouveau
        open(b);
        QVERIFY(!b.store->unlock("je ne sais plus"));
        QVERIFY(b.store->setMasterPassword("nouveau"));
        QVERIFY(!b.store->canRead(Passwords::personal()));
        meet(a, b);
        QCOMPARE(titles(*b.store), QStringList{"Banque=un"});
    }

    void importAddsManyAtOnce()
    {
        Device &a = device('a'), &b = device('b');
        QVERIFY(a.store->setMasterPassword("a"));
        meet(a, b);
        QVERIFY(b.store->setMasterPassword("b"));
        meet(a, b);
        a.outbox.clear();
        QList<Entry> many;
        for (int i = 0; i < 300; ++i)
            many << entry(QStringLiteral("Site %1").arg(i, 3, 10, QLatin1Char('0')), QString::number(i));
        QSignalSpy changed(a.store.get(), &Store::changed);
        QCOMPARE(a.store->putAll(Passwords::personal(), many), 300);
        QCOMPARE(changed.count(), 1);
        QVERIFY(!a.outbox.isEmpty());
        QVERIFY(a.outbox.size() < 10); // par lots, pas une par entrée
        for (const Entry &e : many)
            QCOMPARE(e.id.size(), 16);
        meet(a, b);
        QCOMPARE(b.store->entries(Passwords::personal()).size(), 300);
        QCOMPARE(b.store->entries(Passwords::personal()).first().title, QString("Site 000"));
    }

    void sitesMatch_data()
    {
        QTest::addColumn<QString>("entry");
        QTest::addColumn<QString>("page");
        QTest::addColumn<bool>("match");
        QTest::newRow("même site") << "https://exemple.fr/login" << "https://exemple.fr/" << true;
        QTest::newRow("sans schéma") << "exemple.fr" << "https://exemple.fr/" << true;
        QTest::newRow("majuscules, point final") << "https://Exemple.FR." << "https://exemple.fr/x" << true;
        QTest::newRow("sous-domaine de la page") << "exemple.fr" << "https://compte.exemple.fr/" << true;
        QTest::newRow("www de la page") << "exemple.fr" << "https://www.exemple.fr/" << true;
        QTest::newRow("www de l'entrée") << "www.exemple.fr" << "https://exemple.fr/" << true;
        QTest::newRow("www n'élargit pas") << "www.github.io" << "https://pirate.github.io/" << false;
        QTest::newRow("www sous-domaine") << "www.exemple.fr" << "https://compte.exemple.fr/" << false;
        QTest::newRow("autre site") << "exemple.fr" << "https://exemple.com/" << false;
        QTest::newRow("suffixe sans point") << "exemple.fr" << "https://monexemple.fr/" << false;
        QTest::newRow("domaine parent") << "compte.exemple.fr" << "https://exemple.fr/" << false;
        QTest::newRow("https vers http") << "https://exemple.fr" << "http://exemple.fr/" << false;
        QTest::newRow("sans schéma vers http") << "exemple.fr" << "http://exemple.fr/" << false;
        QTest::newRow("http vers http") << "http://exemple.fr" << "http://exemple.fr/" << true;
        QTest::newRow("http vers https") << "http://exemple.fr" << "https://exemple.fr/" << true;
        QTest::newRow("localhost en clair") << "localhost:8080" << "http://localhost:8080/" << true;
        QTest::newRow("pas un site") << "exemple.fr" << "chrome://settings" << false;
        QTest::newRow("fichier") << "exemple.fr" << "file:///home/x" << false;
        QTest::newRow("entrée vide") << "" << "https://exemple.fr/" << false;
        QTest::newRow("hôte sans point") << "intranet" << "https://intranet/" << false;
    }

    void sitesMatch()
    {
        QFETCH(QString, entry);
        QFETCH(QString, page);
        QFETCH(bool, match);
        QCOMPARE(Passwords::siteMatches(entry, page), match);
    }

    void siteHostIsShort()
    {
        QCOMPARE(Passwords::siteHost("https://www.Exemple.fr:8443/x"), QString("exemple.fr"));
        QCOMPARE(Passwords::siteHost("exemple.fr"), QString("exemple.fr"));
        QCOMPARE(Passwords::siteHost("ftp://exemple.fr"), QString());
        QCOMPARE(Passwords::siteHost("   "), QString());
    }

    void generatedPasswordsAreStrong()
    {
        QSet<QString> seen;
        for (int i = 0; i < 200; ++i) {
            const QString p = Passwords::generate(20, true);
            QCOMPARE(p.size(), 20);
            QVERIFY(std::any_of(p.cbegin(), p.cend(), [](QChar c) { return c.isDigit(); }));
            QVERIFY(std::any_of(p.cbegin(), p.cend(), [](QChar c) { return c.isLetter(); }));
            QVERIFY(std::any_of(p.cbegin(), p.cend(), [](QChar c) { return !c.isLetterOrNumber(); }));
            seen << p;
        }
        QCOMPARE(seen.size(), 200);
        const QString plain = Passwords::generate(12, false);
        QCOMPARE(plain.size(), 12);
        QVERIFY(std::all_of(plain.cbegin(), plain.cend(), [](QChar c) { return c.isLetterOrNumber(); }));
        QCOMPARE(Passwords::generate(3).size(), 8);    // au moins 8
        QCOMPARE(Passwords::generate(1000).size(), 128); // au plus 128
    }

    void roboformExportIsRead()
    {
        const QByteArray csv = "\xef\xbb\xbfName,Url,MatchUrl,Login,Pwd,Note,Folder,RfFieldsV2\r\n"
                               "Banque,https://banque.example/login,https://banque.example/,moi,\"p\"\"a,ss\",,/Finances,\r\n"
                               "Note,,,,,\"ligne 1\nligne 2\",/Notes,\r\n"
                               ",https://mail.example,,moi@mail.example,secret,,,\r\n"
                               "Vide,https://vide.example,,,,,,\r\n";
        QString error;
        const QList<Entry> entries = Passwords::parseCsv(csv, &error);
        QCOMPARE(entries.size(), 3);
        QCOMPARE(entries.at(0).title, QString("Banque"));
        QCOMPARE(entries.at(0).url, QString("https://banque.example/login"));
        QCOMPARE(entries.at(0).login, QString("moi"));
        QCOMPARE(entries.at(0).password, QString("p\"a,ss"));
        QCOMPARE(entries.at(1).notes, QString("ligne 1\nligne 2"));
        QCOMPARE(entries.at(2).title, QString("mail.example")); // sans nom : le site
        QCOMPARE(entries.at(2).password, QString("secret"));
    }

    void otherExportsAreRead()
    {
        // Bitwarden
        QList<Entry> e = Passwords::parseCsv(
            "folder,favorite,type,name,notes,fields,reprompt,login_uri,login_username,login_password,login_totp\n"
            ",,login,Forum,,,0,https://forum.example,pseudo,motdepasse,\n");
        QCOMPARE(e.size(), 1);
        QCOMPARE(e.at(0).title, QString("Forum"));
        QCOMPARE(e.at(0).url, QString("https://forum.example"));
        QCOMPARE(e.at(0).login, QString("pseudo"));
        QCOMPARE(e.at(0).password, QString("motdepasse"));
        // Chrome, séparé par des points-virgules
        e = Passwords::parseCsv("name;url;username;password\nSite;https://site.example;u;p\n");
        QCOMPARE(e.size(), 1);
        QCOMPARE(e.at(0).password, QString("p"));
        // UTF-16 (avec marque d'ordre des octets)
        const QString text = QStringLiteral("name,password\nÉcole,é\n");
        QByteArray utf16("\xff\xfe");
        for (const QChar c : text)
            utf16.append(char(c.unicode() & 0xff)).append(char(c.unicode() >> 8));
        e = Passwords::parseCsv(utf16);
        QCOMPARE(e.size(), 1);
        QCOMPARE(e.at(0).title, QString("École"));
        // Rien de reconnaissable
        QString error;
        QVERIFY(Passwords::parseCsv("a,b,c\n1,2,3\n", &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QVERIFY(Passwords::parseCsv("", &error).isEmpty());
        QVERIFY(!error.isEmpty());
    }

    void conversationSharesItsVault()
    {
        // Alice (a) et Bob (b), dans la conversation « g » ; chacun son coffre personnel
        Device &a = device('a', "alice"), &b = device('b', "bob");
        m_world.groups["g"] = {a.dir.onion, b.dir.onion};
        QVERIFY(a.store->setMasterPassword("alice"));
        QVERIFY(b.store->setMasterPassword("bob"));
        Entry mine = entry("Banque", "à moi");
        QVERIFY(b.store->put(Passwords::personal(), mine));
        QVERIFY(!a.store->exists("g"));
        QVERIFY(!a.store->createVault(Passwords::personal()));
        QVERIFY(!a.store->createVault("inconnue"));
        QVERIFY(a.store->createVault("g"));
        QVERIFY(!a.store->createVault("g")); // déjà là
        Entry wifi = entry("Wifi", "maison");
        QVERIFY(a.store->put("g", wifi));

        meet(a, b, {"g"});
        QVERIFY(b.store->exists("g"));
        QCOMPARE(b.store->existingVaults(), (QStringList{Passwords::personal(), "g"}));
        QCOMPARE(titles(*b.store, "g"), QStringList{"Wifi=maison"});
        Entry tv = entry("Télé", "1234");
        QVERIFY(b.store->put("g", tv));
        meet(a, b, {"g"});
        QCOMPARE(titles(*a.store, "g"), (QStringList{"Télé=1234", "Wifi=maison"}));
        QCOMPARE(a.store->entries("g").first().editedBy, b.dir.onion);

        // Le coffre personnel de Bob ne passe jamais, même par nos postes (sans scope)
        meet(a, b);
        QVERIFY(titles(*a.store).isEmpty());
        QCOMPARE(a.store->unreadable(Passwords::personal()), 0);
        for (const QJsonObject &inv : a.store->inventory())
            for (const QJsonObject &batch : b.store->answer(inv, a.dir.onion))
                QVERIFY(!QJsonDocument(batch).toJson().contains(mine.id.toLatin1()));
    }

    void departedMemberLosesTheNextKey()
    {
        Device &a = device('a', "alice"), &b = device('b', "bob"), &c = device('c', "carole");
        m_world.groups["g"] = {a.dir.onion, b.dir.onion, c.dir.onion};
        for (Device *d : {&a, &b, &c})
            QVERIFY(d->store->setMasterPassword("phrase"));
        QVERIFY(a.store->createVault("g"));
        Entry wifi = entry("Wifi", "ancien");
        QVERIFY(a.store->put("g", wifi));
        meet(a, b, {"g"});
        meet(a, c, {"g"});
        QCOMPARE(titles(*c.store, "g"), QStringList{"Wifi=ancien"});
        const QString before = recordOf(*a.store, wifi.id, "g").value("k").toString();

        // Carole quitte la conversation (elle garde sa vue d'avant) : A change la clé et rechiffre
        Groups stale = m_world.groups;
        c.dir.view = &stale;
        m_world.groups["g"].remove(c.dir.onion);
        a.store->maintain();
        const QString after = recordOf(*a.store, wifi.id, "g").value("k").toString();
        QVERIFY(after != before);
        Entry changed = wifi;
        changed.password = "nouveau";
        QVERIFY(a.store->put("g", changed));
        meet(a, b, {"g"});
        QCOMPARE(titles(*b.store, "g"), QStringList{"Wifi=nouveau"});

        // A ne lui envoie plus rien ; même ce que B a reçu ne lui sert à rien
        meet(a, c, {"g"});
        QCOMPARE(titles(*c.store, "g"), QStringList{"Wifi=ancien"});
        for (const QJsonObject &inv : b.store->inventory({"g"}))
            for (const QJsonObject &batch : b.store->answer(inv, a.dir.onion))
                c.store->merge(batch);
        QVERIFY(!titles(*c.store, "g").contains("Wifi=nouveau"));
    }

    // Le poste qui a signé une entrée est connu à côté de celui qu'elle annonce (que tout membre peut écrire) :
    // rechiffrée lors d'un changement de clé, elle reste « modifiée sur » son poste d'origine, « enregistrée par »
    // celui qui l'a rechiffrée
    void signerIsKnownBesideTheClaimedDevice()
    {
        Device &a = device('a', "alice"), &b = device('b', "bob"), &c = device('c', "carole");
        m_world.groups["g"] = {a.dir.onion, b.dir.onion, c.dir.onion};
        for (Device *d : {&a, &b, &c})
            QVERIFY(d->store->setMasterPassword("phrase"));
        QVERIFY(a.store->createVault("g"));
        meet(a, b, {"g"});
        meet(a, c, {"g"}); // Carole a la clé : son départ en fera changer
        Entry box = entry("Box", "1234");
        QVERIFY(b.store->put("g", box));
        meet(a, b, {"g"});
        QCOMPARE(a.store->entries("g").first().savedBy, b.dir.onion);

        m_world.groups["g"].remove(c.dir.onion); // changement de clé : A rechiffre l'entrée de B
        a.store->maintain();
        const Entry read = a.store->entries("g").first();
        QCOMPARE(read.password, QString("1234"));
        QCOMPARE(read.editedBy, b.dir.onion);
        QCOMPARE(read.savedBy, a.dir.onion);
    }

    void entriesMoveBetweenVaults()
    {
        Device &a = device('a', "alice"), &b = device('b', "bob");
        m_world.groups["g"] = {a.dir.onion, b.dir.onion};
        QVERIFY(a.store->setMasterPassword("alice"));
        QVERIFY(b.store->setMasterPassword("bob"));
        Entry netflix = entry("Netflix", "film");
        QVERIFY(a.store->put(Passwords::personal(), netflix));
        QVERIFY(!a.store->move(Passwords::personal(), "g", netflix.id)); // pas encore de coffre partagé
        QVERIFY(a.store->createVault("g"));
        QVERIFY(a.store->move(Passwords::personal(), "g", netflix.id));
        QVERIFY(titles(*a.store).isEmpty());
        QCOMPARE(titles(*a.store, "g"), QStringList{"Netflix=film"});
        meet(a, b, {"g"});
        QCOMPARE(titles(*b.store, "g"), QStringList{"Netflix=film"});
    }

    void tamperedFileImposesNoKey()
    {
        // Quelqu'un peut écrire le fichier (sauvegarde restaurée, dossier synchronisé), sans le mot de passe maître :
        // il y glisse une clé à lui scellée pour notre poste, et l'annonce d'un de nos postes avec sa clé à lui
        Device &a = device('a'), &b = device('b');
        QVERIFY(a.store->setMasterPassword("a"));
        Entry bank = entry("Banque", "un");
        QVERIFY(a.store->put(Passwords::personal(), bank));
        meet(a, b);
        QVERIFY(b.store->setMasterPassword("b"));
        meet(a, b);
        const QString before = recordOf(*a.store, bank.id).value("k").toString();
        a.store.reset();

        QJsonObject root = fileOf(a);
        const QByteArray ourPub = Protocol::fromB64(root.value("device").toObject().value("pub"));
        const QByteArray theirPrivate = X25519::generatePrivate(), theirPub = X25519::publicKey(theirPrivate);
        const QByteArray theirKey = Crypto::randomBytes(32), fakeSeed = Ed25519::generateSeed();
        const QString nobody = QString(56, QLatin1Char('z')) + ".onion", vault = Passwords::personal();
        QJsonArray kv = root.value("kv").toArray(), dv = root.value("dv").toArray();
        kv << forgedEnvelope(vault, "00000000000000aa", 98, m_now, a.dir.onion, ourPub, theirKey, nobody, fakeSeed)
           << forgedEnvelope(vault, "00000000000000bb", 99, m_now, a.dir.onion, ourPub, theirKey, a.dir.onion,
                             fakeSeed) // « signée par nous », avec une autre clé
           << forgedEnvelope(vault, "00000000000000cc", 99, m_now, a.dir.onion, ourPub, theirKey, b.dir.onion,
                             fakeSeed); // « signée par B », avec une autre clé
        for (const QString &onion : {a.dir.onion, b.dir.onion})
            dv << QJsonObject{{"d", onion}, {"k", Protocol::toB64(theirPub)}, {"ts", double(m_now + 1000)},
                              {"s", Protocol::toB64(Ed25519::sign(fakeSeed, "x"))}};
        root["kv"] = kv;
        root["dv"] = dv;
        writeFile(a, root);

        open(a);
        QVERIFY(a.store->unlock("a"));
        a.store->maintain();
        QCOMPARE(titles(*a.store), QStringList{"Banque=un"});
        Entry mail = entry("Mail", "deux");
        QVERIFY(a.store->put(Passwords::personal(), mail));
        meet(a, b);
        // Toujours la vraie clé, pour l'ancienne entrée comme pour la nouvelle ; rien n'est scellé pour sa clé à lui
        QCOMPARE(recordOf(*a.store, bank.id).value("k").toString(), before);
        QCOMPARE(recordOf(*a.store, mail.id).value("k").toString(), before);
        QCOMPARE(titles(*b.store), (QStringList{"Banque=un", "Mail=deux"}));
        for (const QJsonValue &v : fileOf(a).value("kv").toArray())
            QVERIFY(Protocol::fromB64(v.toObject().value("pk")) != theirPub);
    }

    void keyOfAForgottenDeviceStaysReadable()
    {
        // La clé a été créée par B, délié depuis : sa clé de signature n'est plus connue. Ses entrées se lisent
        // encore, mais la suite est écrite avec une nouvelle clé (rien ne prouve plus que l'enveloppe vient de B)
        Device &a = device('a'), &b = device('b');
        QVERIFY(b.store->setMasterPassword("b"));
        Entry bank = entry("Banque", "un");
        QVERIFY(b.store->put(Passwords::personal(), bank));
        meet(a, b);
        QVERIFY(a.store->setMasterPassword("a"));
        meet(a, b);
        QCOMPARE(titles(*a.store), QStringList{"Banque=un"});
        const QString before = recordOf(*a.store, bank.id).value("k").toString();

        m_world.personOf.remove(b.dir.onion);
        m_world.signingKeys.remove(b.dir.onion);
        open(a);
        QVERIFY(a.store->unlock("a"));
        QCOMPARE(titles(*a.store), QStringList{"Banque=un"});
        Entry mail = entry("Mail", "deux");
        QVERIFY(a.store->put(Passwords::personal(), mail));
        QCOMPARE(titles(*a.store), (QStringList{"Banque=un", "Mail=deux"}));
        QVERIFY(recordOf(*a.store, mail.id).value("k").toString() != before);
        QVERIFY(recordOf(*a.store, bank.id).value("k").toString() != before); // rechiffrée avec la nouvelle
    }

    void hiddenKeyDoesNotBlockTheNextOne()
    {
        // Carole, avant de partir, annonce une génération de plus qu'elle seule détient : la clé doit quand même
        // changer à son départ, et ses générations ne peuvent pas sauter (sinon elle les pousserait au plafond)
        Device &a = device('a', "alice"), &b = device('b', "bob"), &c = device('c', "carole");
        m_world.groups["g"] = {a.dir.onion, b.dir.onion, c.dir.onion};
        for (Device *d : {&a, &b, &c})
            QVERIFY(d->store->setMasterPassword("phrase"));
        QVERIFY(a.store->createVault("g"));
        Entry wifi = entry("Wifi", "ancien");
        QVERIFY(a.store->put("g", wifi));
        meet(a, b, {"g"});
        meet(a, c, {"g"});
        const QString before = recordOf(*a.store, wifi.id, "g").value("k").toString();

        const QByteArray carolePub = Protocol::fromB64(fileOf(c).value("device").toObject().value("pub"));
        const QJsonObject hidden = forgedEnvelope("g", "00000000000000dd", 2, m_now, c.dir.onion, carolePub,
                                                  Crypto::randomBytes(32), c.dir.onion, c.dir.seed);
        const QJsonObject jump = forgedEnvelope("g", "00000000000000ee", 1000000, m_now, c.dir.onion, carolePub,
                                                Crypto::randomBytes(32), c.dir.onion, c.dir.seed);
        QVERIFY(!a.store->merge({{"kv", QJsonArray{jump}}}));
        QVERIFY(a.store->merge({{"kv", QJsonArray{hidden}}}));
        QVERIFY(b.store->merge({{"kv", QJsonArray{hidden}}}));
        // Les nouveaux venus reçoivent toujours une clé
        Device &d = device('d', "denis");
        m_world.groups["g"] << d.dir.onion;
        QVERIFY(d.store->setMasterPassword("phrase"));
        a.store->maintain();
        meet(a, d, {"g"});
        QCOMPARE(titles(*d.store, "g"), QStringList{"Wifi=ancien"});

        // Carole part : la clé change quand même, et Bob lit la suite
        Groups stale = m_world.groups;
        c.dir.view = &stale;
        m_world.groups["g"].remove(c.dir.onion);
        a.store->maintain();
        QVERIFY(recordOf(*a.store, wifi.id, "g").value("k").toString() != before);
        Entry changed = wifi;
        changed.password = "nouveau";
        QVERIFY(a.store->put("g", changed));
        meet(a, b, {"g"});
        QCOMPARE(titles(*b.store, "g"), QStringList{"Wifi=nouveau"});
        meet(a, c, {"g"});
        QVERIFY(!titles(*c.store, "g").contains("Wifi=nouveau"));
    }

    void unlinkedDeviceLosesTheNextKey()
    {
        Device &a = device('a'), &b = device('b');
        QVERIFY(a.store->setMasterPassword("a"));
        Entry e = entry("Banque", "un");
        QVERIFY(a.store->put(Passwords::personal(), e));
        meet(a, b);
        QVERIFY(b.store->setMasterPassword("b"));
        meet(a, b);
        const QString before = recordOf(*a.store, e.id).value("k").toString();
        m_world.personOf.remove(b.dir.onion); // délié
        a.store->maintain();
        QVERIFY(recordOf(*a.store, e.id).value("k").toString() != before);
    }

    // ---- Pentest : Mallory (m), membre de la conversation, détient la clé du coffre partagé et fabrique des lots

    void hiddenKeyHolderLosesTheNextKey()
    {
        // Elle remet aux autres une clé de sa fabrication, sans avoir jamais annoncé de clé de poste : rien ne dit
        // qu'elle la détient, sauf qu'elle l'a remise. Exclue, la clé change quand même
        Device &a = device('a', "alice"), &b = device('b', "bob"), &m = device('m', "mallory");
        m_world.groups["g"] = {m.dir.onion};
        sharedVault({&a, &b});
        Entry wifi = entry("Wifi", "maison");
        QVERIFY(a.store->put("g", wifi));
        const QByteArray key(32, 'm');
        const QString keyId(16, 'f');
        QJsonArray kv;
        for (Device *to : {&a, &b})
            kv.append(forgedEnvelope("g", keyId, 2, m_now, to->dir.onion, publicKeyOf(*to), key, m.dir.onion, m.dir.seed));
        for (Device *to : {&a, &b})
            QVERIFY(to->store->merge({{"kv", kv}}));
        QCOMPARE(recordOf(*a.store, wifi.id, "g").value("k").toString(), keyId); // suivie : elle en a le droit
        m_world.groups["g"].remove(m.dir.onion);
        a.store->maintain();
        QVERIFY(recordOf(*a.store, wifi.id, "g").value("k").toString() != keyId);
        meet(a, b, {"g"});
        QCOMPARE(titles(*b.store, "g"), QStringList{"Wifi=maison"});
    }

    void uselessEnvelopesCannotBlockKeys()
    {
        // Elle remplit les enveloppes : son exclusion change quand même la clé, et nos postes restent servis
        Device &a = device('a', "alice"), &b = device('b', "bob"), &m = device('m', "mallory");
        sharedVault({&a, &b, &m});
        Entry wifi = entry("Wifi", "maison");
        QVERIFY(a.store->put("g", wifi));
        const QString before = recordOf(*a.store, wifi.id, "g").value("k").toString();
        QJsonArray kv;
        for (int i = 0; i < Passwords::MaxEnvelopes + 100; ++i)
            kv.append(forgedEnvelope("g", QString::number(i, 16).rightJustified(16, '0'), 1, m_now + i, m.dir.onion,
                                     publicKeyOf(m), QByteArray(32, 'x'), m.dir.onion, m.dir.seed));
        for (int i = 0; i < kv.size(); i += 500) {
            QJsonArray part;
            for (int k = i; k < kv.size() && k < i + 500; ++k)
                part.append(kv.at(k));
            a.store->merge({{"kv", part}});
        }
        Device &phone = device('p', "alice");
        QVERIFY(phone.store->setMasterPassword("phrase"));
        Entry mine = entry("Banque", "à moi");
        QVERIFY(a.store->put(Passwords::personal(), mine));
        meet(a, phone);
        QCOMPARE(titles(*phone.store), QStringList{"Banque=à moi"});
        m_world.groups["g"].remove(m.dir.onion);
        a.store->maintain();
        QVERIFY(recordOf(*a.store, wifi.id, "g").value("k").toString() != before);
        meet(a, b, {"g"});
        QCOMPARE(titles(*b.store, "g"), QStringList{"Wifi=maison"});
    }

    void manyEnvelopesStillFitInFrames()
    {
        // Elle et ses faux membres multiplient les enveloppes : l'inventaire part toujours, et reste juste
        Device &a = device('a', "alice"), &b = device('b', "bob");
        m_world.groups["g"] = {};
        sharedVault({&a, &b});
        const QString vault(64, 'e'); // un vrai identifiant de groupe, plus long
        m_world.groups[vault] = {a.dir.onion, b.dir.onion};
        const QByteArray pub = X25519::publicKey(X25519::generatePrivate());
        for (int s = 0; s < 12; ++s) {
            const QString onion = QString(54, 'f') + QString::number(s).rightJustified(2, '0') + ".onion";
            const QByteArray seed = Ed25519::generateSeed();
            m_world.signingKeys.insert(onion, Ed25519::publicKey(seed));
            m_world.groups[vault].insert(onion);
            QJsonArray kv;
            for (int i = 0; i < 170; ++i)
                kv.append(forgedEnvelope(vault, QString::number(s * 1000 + i, 16).rightJustified(16, '0'), 1, m_now, onion,
                                         pub, QByteArray(32, 'x'), onion, seed));
            QVERIFY(a.store->merge({{"kv", kv}}));
        }
        for (const QJsonObject &inv : a.store->inventory())
            QVERIFY(QJsonDocument(inv).toJson(QJsonDocument::Compact).size() < 240 * 1024);
        meet(a, b, {vault});
        for (const QJsonObject &inv : b.store->inventory({vault})) // tout est passé : plus rien à renvoyer
            for (const QJsonObject &batch : a.store->answer(inv, b.dir.onion))
                QVERIFY(a.store->visibleTo(batch, b.dir.onion, {vault}).isEmpty());
    }

    void departedDevicesLeaveRoom()
    {
        // Des membres inventés annoncent une clé de poste et s'en vont : un nouveau poste est servi quand même
        Device &a = device('a', "alice"), &m = device('m', "mallory");
        sharedVault({&a, &m});
        const QSet<QString> real = m_world.groups["g"];
        for (int batch = 0; batch < 10; ++batch) {
            QJsonArray dv;
            for (int i = 0; i < 30; ++i) {
                const QString onion = QStringLiteral("faux%1").arg(batch * 30 + i);
                const QByteArray seed = Ed25519::generateSeed(), pub = X25519::publicKey(X25519::generatePrivate());
                const QByteArray ts = QByteArray::number(m_now);
                m_world.signingKeys.insert(onion, Ed25519::publicKey(seed));
                m_world.groups["g"].insert(onion);
                const QByteArray sig = Ed25519::sign(seed, Crypto::pack({"p2pchat-pw-device-v1", onion.toUtf8(), pub, ts}));
                dv.append(QJsonObject{{"d", onion}, {"k", Protocol::toB64(pub)}, {"ts", double(m_now)},
                                      {"s", Protocol::toB64(sig)}});
            }
            a.store->merge({{"dv", dv}});
            m_world.groups["g"] = real;
        }
        Device &phone = device('p', "alice");
        QVERIFY(phone.store->setMasterPassword("phrase"));
        Entry mine = entry("Banque", "à moi");
        QVERIFY(a.store->put(Passwords::personal(), mine));
        meet(a, phone);
        QCOMPARE(titles(*phone.store), QStringList{"Banque=à moi"});
    }

    void unsignedFieldsAreNotKept()
    {
        Device &a = device('a', "alice"), &m = device('m', "mallory");
        sharedVault({&a, &m});
        const QString junk(50000, '!');
        QJsonObject r = signedRecord(m.dir, QString(16, 'a'), m_now, QString(16, 'b'), QByteArray(100, 'x'), "g");
        r.insert("x", junk);
        r.insert("s", r.value("s").toString() + junk);
        QJsonObject e = forgedEnvelope("g", QString(16, 'c'), 1, m_now, m.dir.onion, publicKeyOf(m), QByteArray(32, 'x'),
                                       m.dir.onion, m.dir.seed);
        e.insert("x", junk);
        QJsonObject fresh;
        QVERIFY(a.store->merge({{"en", QJsonArray{r}}, {"kv", QJsonArray{e}}}, &fresh));
        QCOMPARE(fresh.value("en").toArray().size(), 1);
        QCOMPARE(fresh.value("kv").toArray().size(), 1);
        QVERIFY(QJsonDocument(fresh).toJson().size() < 10000);
        QVERIFY(QFileInfo(pathOf(a)).size() < 50000);
    }

    void fullVaultIsBoundedAndRecovers()
    {
        // Elle remplit le coffre d'entrées énormes, puis les efface : il reste borné, et accepte de nouvelles entrées
        Device &a = device('a', "alice"), &m = device('m', "mallory");
        sharedVault({&a, &m});
        const auto fill = [&](int count, int size) {
            for (int i = 0; i < count; i += 100) {
                QJsonArray en;
                for (int k = i; k < i + 100; ++k)
                    en.append(signedRecord(m.dir, QString::number(k, 16).rightJustified(16, '0'), ++m_now,
                                           QString(16, 'b'), QByteArray(size, 'x'), "g"));
                a.store->merge({{"en", en}});
            }
        };
        fill(1000, 20000);
        QVERIFY2(QFileInfo(pathOf(a)).size() < 16 * 1024 * 1024, QByteArray::number(QFileInfo(pathOf(a)).size()));
        fill(5000, 0);
        Entry wifi = entry("Wifi", "maison");
        QVERIFY(a.store->put("g", wifi));
        QCOMPARE(titles(*a.store, "g"), QStringList{"Wifi=maison"});
        for (const QJsonObject &inv : a.store->inventory({"g"})) // tient dans une trame
            QVERIFY(QJsonDocument(inv).toJson(QJsonDocument::Compact).size() < 240 * 1024);
    }

    void strangersCannotWriteElsewhere()
    {
        // Ni dans notre coffre personnel, ni au nom d'un autre, ni en rejouant une version effacée
        Device &a = device('a', "alice"), &m = device('m', "mallory");
        sharedVault({&a, &m});
        Entry wifi = entry("Wifi", "maison");
        QVERIFY(a.store->put("g", wifi));
        const QJsonObject old = recordOf(*a.store, wifi.id, "g");
        QVERIFY(a.store->remove("g", wifi.id));
        const QJsonObject personal = signedRecord(m.dir, QString(16, 'a'), m_now, QString(16, 'b'), QByteArray(9, 'x'));
        QJsonObject forged = signedRecord(m.dir, QString(16, 'a'), m_now, QString(16, 'b'), QByteArray(9, 'x'), "g");
        forged.insert("a", a.dir.onion);
        QJsonObject moved = old; // celle du coffre partagé, dans le personnel
        moved.insert("v", Passwords::personal());
        const QJsonObject envelope = forgedEnvelope(Passwords::personal(), QString(16, 'c'), 2, m_now, a.dir.onion,
                                                    publicKeyOf(a), QByteArray(32, 'x'), m.dir.onion, m.dir.seed);
        QVERIFY(!a.store->merge({{"en", QJsonArray{personal, forged, old, moved}}, {"kv", QJsonArray{envelope}}}));
        QVERIFY(titles(*a.store, "g").isEmpty());
        QVERIFY(m.store->visibleTo({{"en", QJsonArray{personal}}}, m.dir.onion, {"g"}).isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestPasswords)
#include "tst_passwords.moc"
