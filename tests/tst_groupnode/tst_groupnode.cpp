#include "avatar.h"
#include "crypto.h"
#include "devicelink.h"
#include "devicesync.h"
#include "groupnode.h"
#include "edits.h"
#include "gamerecord.h"
#include "apptable.h"
#include "governance.h"
#include "invitation.h"
#include "keystore.h"
#include "passwordsync.h"
#include "passwordtools.h"
#include "peerconnection.h"
#include "person.h"
#include "switchboard.h"
#include "vault.h"

#include <QNetworkProxy>
#include <QFile>
#include <QImage>
#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <cstdio>
#include <deque>

// Traces des nœuds (qInfo, qDebug) : gardées, et montrées seulement quand un test échoue. Sinon, très nombreuses,
// elles atteignent la limite de messages de QtTest, et les traces d'un échec ne sont plus affichées (Windows)
namespace {
std::deque<QString> g_traces;
QElapsedTimer g_clock;
QtMessageHandler g_previousHandler = nullptr;
void keepTraces(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    if (type != QtInfoMsg && type != QtDebugMsg) {
        g_previousHandler(type, context, message);
        return;
    }
    g_traces.push_back(QStringLiteral("%1 ms  %2").arg(g_clock.elapsed(), 6).arg(message));
    if (g_traces.size() > 3000)
        g_traces.pop_front();
}
} // namespace

#include <memory>

// Tests de bout en bout : plusieurs membres (GroupNode) reliés en local par de vraies connexions
// chiffrées, sans Tor. Le Dialer associe chaque adresse onion au port local du membre visé.
// Trousseau en mémoire : chaque scénario tourne aussi coffre ouvert (configuration, historique et fichiers chiffrés)
class MemoryKeyStore : public KeyStore
{
public:
    QByteArray key;
    Status load(QByteArray &out, QString *) override
    {
        if (key.isEmpty())
            return NotFound;
        out = key;
        return Ok;
    }
    Status save(const QByteArray &k, QString *) override
    {
        key = k;
        return Ok;
    }
};

class TestGroupNode : public QObject
{
    Q_OBJECT

private:
    struct Peer
    {
        QString onion, nick;
        std::unique_ptr<QSettings> settings;
        std::unique_ptr<GroupStore> store;
        std::unique_ptr<GroupNode> node;
        QList<QJsonObject> added;   // messageAdded
        QList<QJsonObject> received; // messagesReceived
        int catchUpBatches = 0;
        QStringList system;          // memberAdded, presenceChanged, identityRejected, invalidMessage
    };

    std::unique_ptr<QTemporaryDir> m_dir; // un par test : historiques et réglages repartent de zéro
    MemoryKeyStore m_keyStore;
    std::unique_ptr<QSettings> m_vaultSettings;

    static bool sealed()
    {
        QFETCH_GLOBAL(bool, sealed);
        return sealed;
    }
    GroupNode::Timing m_timing;            // délais des membres créés ensuite (réglables par un test)
    std::map<char, std::unique_ptr<Peer>> m_peers;
    QHash<QString, Peer *> m_byOnion;      // adresse -> membre qui y répond
    QSet<QPair<QString, QString>> m_cut;   // liens impossibles (dans un sens comme dans l'autre)

    static GroupNode::Timing fastTiming()
    {
        GroupNode::Timing t;
        t.retryIntervalMs = 200;
        t.firstDialDelayMs = 0;
        t.redialDelayMs = 50;
        t.presenceGraceMs = 400;
        t.presenceBatchMs = 30;
        t.typingShownMs = 500;
        t.fileTickMs = 20;
        t.fileRequestTimeoutMs = 1000;
        return t;
    }

    Peer &peer(char name)
    {
        auto &p = m_peers[name];
        if (p)
            return *p;
        p = std::make_unique<Peer>();
        p->onion = QString(56, QLatin1Char(name)) + ".onion";
        p->nick = QStringLiteral("Membre %1").arg(QChar(name).toUpper());
        p->settings = std::make_unique<QSettings>(m_dir->filePath(QStringLiteral("%1.ini").arg(name)),
                                                  QSettings::IniFormat);
        p->store = std::make_unique<GroupStore>(*p->settings);
        p->store->ensureIdentity();
        p->store->setNickname(p->nick);
        start(*p, name);
        return *p;
    }

    // (Re)crée le nœud d'un membre, sur ses réglages et son historique
    void start(Peer &p, char name)
    {
        p.node.reset();
        p.node = std::make_unique<GroupNode>(*p.store, m_dir->filePath(QStringLiteral("%1.jsonl").arg(name)),
                                             m_timing);
        QVERIFY(p.node->listen());
        p.node->setFilesDir(m_dir->filePath(QStringLiteral("%1-fichiers").arg(name)));
        const QString self = p.onion;
        p.node->setDialer([this, self](const QString &onion) {
            auto *s = new QTcpSocket;
            s->setProxy(QNetworkProxy::NoProxy);
            Peer *target = m_byOnion.value(onion);
            const bool cut = m_cut.contains({self, onion}) || m_cut.contains({onion, self});
            // Injoignable : port fermé (connexion refusée tout de suite)
            s->connectToHost(QHostAddress::LocalHost, target && !cut ? target->node->port() : 1);
            return s;
        });
        m_byOnion.insert(p.onion, &p);
        Peer *pp = &p;
        connect(p.node.get(), &GroupNode::messageAdded, this,
                [pp](const QJsonObject &m, bool, GroupNode::Trust) { pp->added << m; });
        connect(p.node.get(), &GroupNode::messagesReceived, this, [pp](const QList<QJsonObject> &l, bool catchUp) {
            pp->received << l;
            pp->catchUpBatches += catchUp ? 1 : 0;
        });
        connect(p.node.get(), &GroupNode::memberAdded, this,
                [pp](const QString &, const QString &nick, bool) { pp->system << "membre " + nick; });
        connect(p.node.get(), &GroupNode::presenceChanged, this,
                [pp](const QString &, const QString &nick, bool online, const QString &) {
                    pp->system << (online ? "en ligne " : "hors ligne ") + nick;
                });
        connect(p.node.get(), &GroupNode::identityRejected, this,
                [pp](const QString &, const QString &nick) { pp->system << "identité refusée " + nick; });
        connect(p.node.get(), &GroupNode::keyReplaced, this,
                [pp](const QString &, const QString &nick) { pp->system << "clé remplacée " + nick; });
        connect(p.node.get(), &GroupNode::invalidMessage, this,
                [pp](const QString &author) { pp->system << "message falsifié " + author; });
        connect(p.node.get(), &GroupNode::memberExcluded, this,
                [pp](const QString &, const QString &nick, const QString &by) { pp->system << "exclu " + nick + " par " + by; });
        connect(p.node.get(), &GroupNode::excludedFromGroup, this,
                [pp](const QString &by) { pp->system << "nous exclus par " + by; });
        connect(p.node.get(), &GroupNode::secretRenewed, this,
                [pp](const QString &by) { pp->system << "secret renouvelé par " + by; });
        connect(p.node.get(), &GroupNode::adminChanged, this,
                [pp](const QString &, const QString &nick, bool admin, const QString &by) {
                    pp->system << (admin ? "admin " : "plus admin ") + nick + " par " + by;
                });
        connect(p.node.get(), &GroupNode::sharedNameChanged, this,
                [pp](const QString &name, const QString &by) { pp->system << "nom " + name + " par " + by; });
        connect(p.node.get(), &GroupNode::memberLeft, this,
                [pp](const QString &, const QString &nick) { pp->system << "parti " + nick; });
    }

    static Invitation invitation(Peer &p)
    {
        return {p.store->secret(), p.onion, p.nick, p.store->identityKey(), p.node->groupId()};
    }

    static bool linked(Peer &a, Peer &b)
    {
        return a.node->isConnected(b.onion) && b.node->isConnected(a.onion);
    }

    // Pourquoi deux membres ne sont pas reliés : dernière erreur de chaque côté
    static QByteArray whyNotLinked(Peer &a, Peer &b)
    {
        return QStringLiteral("%1 -> %2 : « %3 » ; %2 -> %1 : « %4 »")
            .arg(a.nick, b.nick, a.node->lastError(b.onion), b.node->lastError(a.onion))
            .toUtf8();
    }

    // A crée le groupe ; B rejoint avec le code de A, C avec celui de B
    void mesh()
    {
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        QCOMPARE(b.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        b.node->setOnline(b.onion);
        QVERIFY2(QTest::qWaitFor([&] { return linked(a, b); }), whyNotLinked(a, b).constData());
        QCOMPARE(c.node->join(invitation(b)), GroupNode::JoinResult::Joined);
        c.node->setOnline(c.onion);
        QVERIFY2(QTest::qWaitFor([&] { return linked(b, c); }), whyNotLinked(b, c).constData());
        QVERIFY2(QTest::qWaitFor([&] { return linked(a, c); }), whyNotLinked(a, c).constData()); // C a découvert A par la liste des membres de B
    }

    static int countId(const QList<QJsonObject> &list, const QString &id)
    {
        return int(std::count_if(list.cbegin(), list.cend(),
                                 [&](const QJsonObject &m) { return Protocol::Message::id(m) == id; }));
    }

private slots:
    void initTestCase()
    {
        g_clock.start();
        g_previousHandler = qInstallMessageHandler(keepTraces);
    }

    void cleanupTestCase() { qInstallMessageHandler(g_previousHandler); }

    void initTestCase_data()
    {
        QTest::addColumn<bool>("sealed");
        QTest::newRow("en clair") << false;
        QTest::newRow("coffre ouvert") << true;
    }

    void init()
    {
        m_timing = fastTiming();
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        if (sealed()) {
            m_vaultSettings = std::make_unique<QSettings>(m_dir->filePath("coffre.ini"), QSettings::IniFormat);
            QCOMPARE(Vault::open(*m_vaultSettings, &m_keyStore, {}, nullptr), Vault::Ready);
        }
    }

    void cleanup()
    {
        if (QTest::currentTestFailed()) {
            std::fprintf(stdout, "---- traces de %s (les %d dernières)\n", QTest::currentTestFunction(),
                         int(g_traces.size()));
            for (const QString &line : g_traces)
                std::fprintf(stdout, "%s\n", line.toLocal8Bit().constData());
            std::fprintf(stdout, "----\n");
            std::fflush(stdout);
        }
        g_traces.clear();
        for (auto &p : m_peers)
            if (p.second->node)
                p.second->node->closeAll();
        m_peers.clear();
        m_byOnion.clear();
        m_cut.clear();
        Vault::close();
        m_vaultSettings.reset();
        m_dir.reset();
    }

    void joinBuildsFullMesh()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        for (Peer *p : {&a, &b, &c})
            QCOMPARE(p->store->members().size(), 2);
        QVERIFY(c.store->isMember(a.onion));
        QVERIFY(a.system.contains("membre Membre B"));
        QVERIFY(a.system.contains("membre Membre C"));
        QVERIFY(c.node->relayedOnline().isEmpty()); // tout le monde est relié directement
        QVERIFY(a.node->canSend());
    }

    void messageReachesEveryoneOnce()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QJsonObject sent = a.node->sendMessage("Bonjour à tous");
        QVERIFY(!sent.isEmpty());
        const QString id = Protocol::Message::id(sent);
        QTRY_COMPARE(countId(b.added, id), 1);
        QTRY_COMPARE(countId(c.added, id), 1);
        QTest::qWait(200); // les relais arrivent aussi : toujours une seule fois
        QCOMPARE(countId(b.added, id), 1);
        QCOMPARE(countId(c.added, id), 1);
        QCOMPARE(countId(a.added, id), 1); // le nôtre aussi, affiché une fois
        QCOMPARE(b.received.size(), 1);
        QCOMPARE(b.catchUpBatches, 0); // reçu en direct
        QCOMPARE(b.node->verify(b.added.last(), false), GroupNode::Trust::Verified);
    }

    void messageIsRelayedWhenNoDirectLink()
    {
        // A et C ne peuvent pas se joindre : le message de A passe par B
        m_cut.insert({QString(56, 'a') + ".onion", QString(56, 'c') + ".onion"});
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        c.node->join(invitation(b));
        c.node->setOnline(c.onion);
        QTRY_VERIFY(linked(b, c));
        QTRY_COMPARE(c.node->relayedOnline().value(a.onion), b.onion); // « en ligne via B »
        QVERIFY(!c.node->isConnected(a.onion));

        const QString id = Protocol::Message::id(a.node->sendMessage("par relais"));
        QTRY_COMPARE(countId(c.added, id), 1);
        QCOMPARE(c.node->verify(c.added.last(), false), GroupNode::Trust::Verified); // signé par A, pas par B
    }

    void reactionsPropagate()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QString id = Protocol::Message::id(a.node->sendMessage("On vote ?"));
        QTRY_COMPARE(countId(b.added, id), 1);
        b.node->react(id, QStringLiteral("👍"));
        QTRY_COMPARE(a.node->reactionSummary(id).size(), 1);
        QTRY_COMPARE(c.node->reactionSummary(id).size(), 1);
        QCOMPARE(c.node->reactionSummary(id).first().authors, QStringList({b.onion}));
        QVERIFY(b.node->reactionSummary(id).first().mine);

        b.node->react(id, QStringLiteral("👍")); // la retirer
        QTRY_VERIFY(a.node->reactionSummary(id).isEmpty());
        QTRY_VERIFY(c.node->reactionSummary(id).isEmpty());
        b.node->react(id, QStringLiteral("pas un émoji autorisé"));
        QTest::qWait(100);
        QVERIFY(a.node->reactionSummary(id).isEmpty());
    }

    void offlineMemberCatchesUp()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        c.node->setOffline();
        QTRY_VERIFY(!a.node->isConnected(c.onion));
        const QString id1 = Protocol::Message::id(a.node->sendMessage("pendant ton absence"));
        const QString id2 = Protocol::Message::id(b.node->sendMessage("moi aussi"));
        const QString react = id1;
        a.node->react(react, QStringLiteral("🎉"));
        QTest::qWait(100);
        QCOMPARE(countId(c.added, id1), 0);

        c.node->setOnline(c.onion);
        QTRY_COMPARE(countId(c.added, id1), 1);
        QTRY_COMPARE(countId(c.added, id2), 1);
        QTRY_COMPARE(c.node->reactionSummary(react).size(), 1); // les réactions aussi
        QVERIFY(c.catchUpBatches > 0);                           // signalé comme rattrapage
        QTest::qWait(200); // A et B envoient tous deux leur inventaire : pas de doublon
        QCOMPARE(countId(c.added, id1), 1);
    }

    void typingIndicator()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b');
        QSignalSpy typing(b.node.get(), &GroupNode::typingChanged);
        a.node->typing();
        QTRY_COMPARE(b.node->typingMembers(), QStringList({a.onion}));
        a.node->sendMessage("fini"); // son message arrive : il n'écrit plus
        QTRY_VERIFY(b.node->typingMembers().isEmpty());
        a.node->typing();
        QTRY_COMPARE(b.node->typingMembers(), QStringList({a.onion}));
        QTRY_VERIFY_WITH_TIMEOUT(b.node->typingMembers().isEmpty(), 2000); // expire tout seul
        QVERIFY(!typing.isEmpty());
    }

    void forgedMessageIsRejected()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        // B fabrique un message au nom de C, signé avec sa propre clé
        const QJsonObject forged = Protocol::Message::create(b.store->identitySeed(), c.onion, c.nick,
                                                             "Je démissionne", QDateTime::currentMSecsSinceEpoch());
        b.node->sendTo(a.onion, forged);
        QTRY_VERIFY(a.system.contains("message falsifié " + c.nick));
        QCOMPARE(countId(a.added, Protocol::Message::id(forged)), 0);
    }

    void malformedRecordsAreRefused()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b');
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        // Bien signés par B, mais de forme inacceptable : ils feraient déborder les trames de synchronisation
        auto signedBy = [&](QJsonObject m) {
            m.insert("s", Protocol::toB64(Ed25519::sign(b.store->identitySeed(), Protocol::Message::signingBytes(m))));
            return m;
        };
        QJsonObject longId = Protocol::Message::create(b.store->identitySeed(), b.onion, b.nick, "id", now);
        longId.insert("id", QString(Protocol::Message::MaxIdLength + 1, 'f'));
        const QJsonObject future = Protocol::Message::create(b.store->identitySeed(), b.onion, b.nick, "futur",
                                                             now + 3 * Protocol::Message::MaxClockSkewMs);
        const QJsonObject huge = Protocol::Message::create(b.store->identitySeed(), b.onion, b.nick,
                                                           QString(Protocol::Message::MaxRecordBytes, 'x'), now);
        b.node->sendTo(a.onion, signedBy(longId));
        b.node->sendTo(a.onion, future);
        b.node->sendTo(a.onion, huge);
        b.node->sendTo(a.onion, {{"t", "sync"}, {"m", QJsonArray{signedBy(longId), future}}});
        // Un message normal passe ensuite : la connexion tient
        const QString ok = Protocol::Message::id(b.node->sendMessage("Toujours là"));
        QTRY_COMPARE(countId(a.added, ok), 1);
        QVERIFY(a.node->isConnected(b.onion));
        QCOMPARE(countId(a.added, Protocol::Message::id(longId)), 0);
        QCOMPARE(countId(a.added, Protocol::Message::id(future)), 0);
        QCOMPARE(countId(a.added, Protocol::Message::id(huge)), 0);
    }

    void proposedKeyGivesWayToDialedOne()
    {
        Peer &a = peer('a'), &b = peer('b'), &t = peer('t');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        // T est dans le groupe, mais A ne l'a jamais joint : B le présente avec une clé à lui
        t.store->setSecret(a.store->secret());
        t.node->setOnline(t.onion);
        b.node->sendTo(a.onion, {{"t", "members"},
                                 {"m", QJsonArray{QJsonObject{{"o", t.onion},
                                                              {"n", t.nick},
                                                              {"k", Protocol::toB64(b.store->identityKey())}}}}});
        // A compose l'adresse de T : Tor garantit qu'il joint T, dont la vraie clé remplace celle de B
        QTRY_VERIFY(a.node->isConnected(t.onion));
        QCOMPARE(a.store->pinnedKey(t.onion), t.store->identityKey());
        QVERIFY(a.store->isKeyConfirmed(t.onion));
        QVERIFY(a.system.contains("clé remplacée " + t.nick));
        // Désormais confirmée : une autre clé proposée ne passe plus
        QCOMPARE(a.store->pinKey(t.onion, b.store->identityKey(), 1), GroupStore::Pin::Refused);
        QCOMPARE(a.store->pinKey(t.onion, b.store->identityKey(), 1, true), GroupStore::Pin::Refused);
    }

    void impostorIsRejected()
    {
        Peer &a = peer('a'), &b = peer('b');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        b.node->join(invitation(a)); // B mémorise la clé de A
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        b.node->setOffline();
        QTRY_VERIFY(!a.node->isConnected(b.onion));

        // M connaît le secret du groupe et se fait passer pour A (même adresse), avec sa propre clé
        Peer &m = peer('m');
        m.store->setSecret(a.store->secret());
        m.store->setNickname(a.nick);
        m.store->setMembers({{b.onion, b.nick}});
        a.node->setOffline();
        m.onion = a.onion;
        m_byOnion.insert(a.onion, &m); // l'adresse de A mène à M
        m.node->setOnline(a.onion);
        b.node->setOnline(b.onion);
        QTRY_VERIFY(b.system.contains("identité refusée " + a.nick));
        QTest::qWait(100);
        QVERIFY(!b.node->isConnected(a.onion));
    }

    void wrongSecretCannotConnect()
    {
        Peer &a = peer('a'), &b = peer('b');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        Invitation bad = invitation(a);
        bad.secret = Crypto::randomBytes(16); // code d'un autre groupe, ou falsifié
        b.node->join(bad);
        b.node->setOnline(b.onion);
        QTRY_VERIFY(!b.node->lastError(a.onion).isEmpty());
        QVERIFY(!b.node->isConnected(a.onion));
        QVERIFY(!a.node->isConnected(b.onion));
    }

    void departureAnnouncedAfterGrace()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b');
        // Coupure brève : B revient avant la fin du délai de grâce, rien n'est annoncé
        b.node->setOffline();
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QTest::qWait(600);
        QVERIFY(!a.system.contains("hors ligne " + b.nick));

        // Disparition : annoncée, mais seulement après le délai de grâce
        b.node->setOffline();
        QTRY_VERIFY(!a.node->isConnected(b.onion));
        QVERIFY(!a.system.contains("hors ligne " + b.nick));
        QTRY_VERIFY(a.system.contains("hors ligne " + b.nick));
    }

    void historyIsReloaded()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b');
        const QString id = Protocol::Message::id(a.node->sendMessage("à garder"));
        QTRY_COMPARE(countId(b.added, id), 1);
        b.node->react(id, QStringLiteral("❤️"));
        QTRY_COMPARE(a.node->reactionSummary(id).size(), 1);

        // Redémarrage de A : messages et réactions relus et vérifiés
        a.added.clear();
        start(a, 'a');
        a.node->loadHistory();
        QCOMPARE(countId(a.added, id), 1);
        QCOMPARE(a.node->verify(a.added.last(), true), GroupNode::Trust::Verified);
        QVERIFY(a.node->isMine(id));
        QCOMPARE(a.node->reactionSummary(id).size(), 1);

        // Historique vidé : plus rien au prochain démarrage, ni par synchronisation
        a.node->clearHistory();
        a.added.clear();
        start(a, 'a');
        a.node->loadHistory();
        QVERIFY(a.added.isEmpty());
    }

    // ---------------------------------------------------------------- Jeux

    // La table d'un jeu : ses seuls événements, auteur ramené au joueur, refaits quand quelque chose change (et
    // seulement alors), manches liées à ce poste, état local gardé sous le nom du jeu
    void gameTableFollowsItsGame()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b');
        QTRY_COMPARE(b.node->groupId(), a.node->groupId());
        Apps::Table ta(*a.node, *a.store, "go"), tb(*b.node, *b.store, "go");
        QSignalSpy added(&tb, &Apps::Table::eventAdded);
        QVERIFY(tb.events().isEmpty());
        const quint64 empty = tb.revision();
        QCOMPARE(tb.revision(), empty); // rien de neuf : pas refaite

        const QString round = ta.newRound();
        QVERIFY(Apps::createdBy(round, a.onion));
        QVERIFY(!Apps::createdBy(round, b.onion));
        QVERIFY(ta.publish(round, "challenge", "9;b;3;x"));
        QVERIFY(!a.node->sendGameRecord("haze", "2026-12-01", "result", "1;0").isEmpty()); // un autre jeu
        QTRY_COMPARE(tb.events().size(), 1);
        QTRY_COMPARE(added.size(), 1);
        const Apps::Event e = tb.events().first();
        QCOMPARE(e.round, round);
        QCOMPARE(e.kind, QString("challenge"));
        QCOMPARE(e.payload, QString("9;b;3;x"));
        QCOMPARE(e.author, a.onion);
        QCOMPARE(e.player, b.node->playerOf(a.onion));
        QCOMPARE(added.first().at(0).value<Apps::Event>().id, e.id);
        QVERIFY(!added.first().at(1).toBool()); // pas le nôtre
        QVERIFY(tb.revision() != empty);
        QCOMPARE(tb.me(), b.node->ownPlayer());

        // État local : sous le nom du jeu, jamais publié
        tb.setLocalState("Progress", "2026-12-01;E5");
        QCOMPARE(tb.localState("Progress"), QByteArray("2026-12-01;E5"));
        QCOMPARE(b.store->gameState("goProgress"), QByteArray("2026-12-01;E5"));
        QVERIFY(ta.localState("Progress").isEmpty());

        // Historique effacé : la table suit
        const quint64 before = tb.revision();
        b.node->clearHistory();
        QVERIFY(tb.events().isEmpty());
        QVERIFY(tb.revision() != before);
    }

    // Enregistrements de jeu : relayés, synchronisés avec un absent, relus au redémarrage ; jamais affichés comme
    // messages ; ni envoyés à une version qui ne les comprend pas, ni acceptés falsifiés
    void gameRecordsTravelLikeReactions()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        const QJsonObject r = a.node->sendGameRecord("haze", "2026-12-01", "result", "1234;0,1,2");
        QVERIFY(!r.isEmpty());
        const QString id = Protocol::Message::id(r);
        QTRY_COMPARE(b.node->gameRecords("haze").size(), 1);
        QTRY_COMPARE(c.node->gameRecords("haze").size(), 1);
        QCOMPARE(Apps::payload(c.node->gameRecords("haze").first()), QString("1234;0,1,2"));
        QVERIFY(c.node->gameRecords("autre").isEmpty());
        QCOMPARE(countId(b.added, id), 0); // pas un message
        QVERIFY(!a.node->canEdit(id));
        QVERIFY(a.node->sendGameRecord("haze", "", "result", "x").isEmpty()); // manche vide : refusé
        QVERIFY(a.node->sendGameRecord("haze", "r", "result", QString(Apps::MaxPayloadLength + 1, 'x')).isEmpty());

        // Un nouveau membre le reçoit par synchronisation ; une version 18 ne le reçoit pas
        Peer &d = peer('d'), &e = peer('e');
        QCOMPARE(d.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        e.node->setAdvertisedVersion(18);
        QCOMPARE(e.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        e.node->setOnline(e.onion);
        QTRY_COMPARE(d.node->gameRecords("haze").size(), 1);
        QTRY_VERIFY(linked(a, e));
        QTest::qWait(200);
        QVERIFY(e.node->gameRecords("haze").isEmpty());

        // Signé par un autre que son auteur annoncé : refusé
        QJsonObject forged = Apps::create(c.store->identitySeed(), b.onion, "haze", "2026-12-01", "result", "1;0",
                                           QDateTime::currentMSecsSinceEpoch());
        Protocol::Message::bindToGroup(forged, c.store->identitySeed(), c.node->groupId());
        c.node->sendTo(a.onion, forged);
        QTest::qWait(150);
        QCOMPARE(a.node->gameRecords("haze").size(), 1);

        // Relu au redémarrage
        start(a, 'a');
        a.node->loadHistory();
        a.node->setOnline(a.onion);
        QCOMPARE(a.node->gameRecords("haze").size(), 1);
        QVERIFY(a.node->isMine(id));
        // Un joueur est une personne : sa clé de personne (cf. person.h)
        QCOMPARE(a.node->playerOf(a.onion), QString::fromLatin1(a.store->personKey().toHex()));
        QTRY_COMPARE(a.node->playerOf(b.onion), QString::fromLatin1(b.store->personKey().toHex()));
        QCOMPARE(a.node->playerOf(QString(56, 'z') + ".onion"), QString(56, 'z') + ".onion"); // inconnu : le poste
        QTRY_COMPARE(a.node->playerCount(), 5);
    }

    // ---------------------------------------------------------------- Fichiers

    QString sourceFile(const QString &name, const QByteArray &content)
    {
        const QString path = m_dir->filePath("envoi-" + name);
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(content);
        return path;
    }

    QByteArray contentOf(Peer &p, const QString &id)
    {
        const QString out = m_dir->filePath("export-" + p.nick + "-" + id.left(8));
        if (!p.node->files().exportTo(id, out))
            return {};
        QFile f(out);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }

    static QString fileId(const QJsonObject &msg)
    {
        const auto info = Files::FileInfo::fromJson(msg.value("f").toObject());
        return info ? info->id() : QString();
    }

    void smallFileIsDownloadedAutomatically()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QByteArray content = Crypto::randomBytes(300 * 1024);
        QString error;
        const QJsonObject msg = a.node->sendFile(sourceFile("photo.raw", content), "Regardez", {}, &error);
        QVERIFY2(!msg.isEmpty(), qPrintable(error));
        const QString id = fileId(msg);
        QCOMPARE(a.node->fileState(id).kind, GroupNode::FileState::Complete);
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(b, id), content);
        QCOMPARE(contentOf(c, id), content);
        // L'annonce est un message authentique, avec sa légende
        QCOMPARE(countId(b.added, Protocol::Message::id(msg)), 1);
        QVERIFY(b.node->verifiedFile(b.added.last(), false));
        QCOMPARE(Protocol::Message::caption(b.added.last(), true), QString("Regardez"));
    }

    void bigFileOnlyOnDemand()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QByteArray content = Crypto::randomBytes(int(Files::AutoDownloadBytes) + 500 * 1024);
        QString error;
        const QString id = fileId(a.node->sendFile(sourceFile("video.mp4", content), {}, {}, &error));
        QVERIFY2(!id.isEmpty(), qPrintable(error));
        QTRY_COMPARE(countId(b.added, Protocol::Message::id(a.added.last())), 1);
        QTest::qWait(200);
        QCOMPARE(b.node->fileState(id).kind, GroupNode::FileState::NotDownloaded); // plus de 2 Mo : sur demande
        QCOMPARE(b.node->fileState(id).total, Files::FileInfo::expectedChunks(content.size()));

        QSignalSpy progress(b.node.get(), &GroupNode::fileChanged);
        b.node->download(id);
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(b, id), content);
        QVERIFY(progress.count() > 3); // progression signalée en route
        QCOMPARE(b.node->binaryChunksReceived(), Files::FileInfo::expectedChunks(content.size())); // tout en binaire
        QCOMPARE(c.node->fileState(id).kind, GroupNode::FileState::NotDownloaded); // C n'a rien demandé
        QVERIFY(!c.node->files().has(id));
    }

    void servedByAnotherMember()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QByteArray content = Crypto::randomBytes(3 * 1024 * 1024);
        const QString id = fileId(a.node->sendFile(sourceFile("archive.zip", content)));
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);
        b.node->download(id);
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);

        a.node->setOffline(); // l'auteur n'est plus là : B, qui l'a, le fournit
        QTRY_VERIFY(!c.node->isConnected(a.onion));
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);
        c.node->download(id);
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(c, id), content);
    }

    void resumesAfterCutAndRestart()
    {
        mesh();
        Peer &a = peer('a'), &c = peer('c');
        const QByteArray content = Crypto::randomBytes(4 * 1024 * 1024);
        const QString id = fileId(a.node->sendFile(sourceFile("gros.iso", content)));
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);

        // Coupure au milieu : C passe hors ligne après 5 morceaux
        int cutAt = -1;
        auto cut = connect(c.node.get(), &GroupNode::fileChanged, this, [&] {
            if (cutAt < 0 && c.node->fileState(id).received >= 5) {
                cutAt = c.node->fileState(id).received;
                QTimer::singleShot(0, c.node.get(), &GroupNode::setOffline);
            }
        });
        c.node->download(id);
        QTRY_VERIFY(cutAt >= 0);
        disconnect(cut);
        QTRY_VERIFY(!c.node->hasConnections());
        const int afterCut = c.node->fileState(id).received;
        QVERIFY(afterCut >= cutAt && afterCut < c.node->fileState(id).total);
        QCOMPARE(c.node->fileState(id).kind, GroupNode::FileState::Waiting);

        // Redémarrage complet de C : le téléchargement reprend là où il en était
        start(c, 'c');
        c.node->loadHistory();
        QCOMPARE(c.node->fileState(id).received, afterCut);
        c.node->setOnline(c.onion);
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(c, id), content);
    }

    void corruptedSourceIsAvoided()
    {
        // Coffre ouvert : un morceau abîmé sur le disque ne se déchiffre plus, B ne le fournit donc pas (cf.
        // tst_filestore) ; il faut un magasin en clair pour qu'il en serve un faux
        if (sealed())
            QSKIP("magasin en clair seulement");
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QByteArray content = Crypto::randomBytes(3 * 1024 * 1024);
        const QString id = fileId(a.node->sendFile(sourceFile("donnees.bin", content)));
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);
        b.node->download(id);
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);
        // Le fichier de B s'abîme (ou B triche) ; A s'absente
        {
            QFile f(b.node->files().dir() + "/" + id);
            QVERIFY(f.open(QIODevice::ReadWrite) && f.seek(Files::ChunkBytes + 10));
            f.write("abime");
        }
        a.node->setOffline();
        QTRY_VERIFY(!c.node->isConnected(a.onion));
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);
        c.node->download(id);
        // Le morceau faux de B est refusé, B est écarté : C attend une autre source
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::Waiting);
        QTest::qWait(200);
        QVERIFY(c.node->fileState(id).kind != GroupNode::FileState::Complete);
        a.node->setOnline(a.onion); // l'auteur revient : C termine auprès de lui
        QTRY_COMPARE_WITH_TIMEOUT(c.node->fileState(id).kind, GroupNode::FileState::Complete, 10000);
        QCOMPARE(contentOf(c, id), content);
    }

    void previousVersionGetsJsonChunks()
    {
        // B se présente comme une version 9 : les morceaux lui arrivent en JSON (base64), et ça marche
        Peer &a = peer('a'), &b = peer('b');
        b.node->setAdvertisedVersion(9);
        a.node->createGroup();
        a.node->setOnline(a.onion);
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QCOMPARE(a.node->peerVersion(b.onion), 9);
        const QByteArray content = Crypto::randomBytes(1024 * 1024);
        const QString id = fileId(a.node->sendFile(sourceFile("compat.bin", content)));
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(b, id), content);
        QCOMPARE(b.node->binaryChunksReceived(), 0);
    }

    void multipleSourcesShareTheWork()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QByteArray content = Crypto::randomBytes(3 * 1024 * 1024); // 20 morceaux, pas automatique
        const QString id = fileId(a.node->sendFile(sourceFile("gros.bin", content)));
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::NotDownloaded); // annonce reçue
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);
        b.node->download(id);
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);
        // A et B l'ont : C le demande aux deux à la fois
        QSet<QString> seen; // sources vues pendant le téléchargement
        QObject guard;
        connect(c.node.get(), &GroupNode::fileChanged, &guard, [&](const QString &changed) {
            if (changed == id)
                for (const QString &source : c.node->fileState(id).sources)
                    seen.insert(source);
        });
        c.node->download(id);
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(c, id), content);
        QVERIFY(seen.contains(a.onion));
        QVERIFY(seen.contains(b.onion));
    }

    void partialHolderIsASource()
    {
        // B n'a qu'un morceau sur deux et ne joint pas A ; C ne joint d'abord que B (sinon A, plus rapide, pourrait
        // tout lui envoyer avant que C apprenne ce qu'a B), puis les deux
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QByteArray content = Crypto::randomBytes(3 * 1024 * 1024);
        const QString id = fileId(a.node->sendFile(sourceFile("gros.bin", content)));
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);
        const auto info = a.node->files().info(id);
        QVERIFY(info && b.node->files().begin(*info));
        for (int i = 0; i < info->chunkCount(); i += 2)
            b.node->files().writeChunk(id, i, a.node->files().readChunk(id, i));
        m_cut.insert({a.onion, b.onion});
        m_cut.insert({a.onion, c.onion});
        b.node->setOffline();
        c.node->setOffline();
        QTRY_VERIFY(!a.node->isConnected(b.onion) && !a.node->isConnected(c.onion));
        start(b, 'b');
        start(c, 'c');
        b.node->loadHistory(); // l'annonce du fichier, comme au lancement de l'application
        c.node->loadHistory();
        b.node->download(id); // reprise : rien de neuf à attendre de C, mais B annonce ce qu'il a
        b.node->setOnline(b.onion);
        c.node->setOnline(c.onion);
        QTRY_VERIFY(linked(b, c));
        QVERIFY(!b.node->isConnected(a.onion));
        QVERIFY(!c.node->isConnected(a.onion));

        QSet<QString> seen; // sources vues pendant le téléchargement
        QObject guard;
        connect(c.node.get(), &GroupNode::fileChanged, &guard, [&](const QString &changed) {
            if (changed == id)
                for (const QString &source : c.node->fileState(id).sources)
                    seen.insert(source);
        });
        c.node->download(id);
        QTRY_COMPARE(c.node->fileState(id).received, (info->chunkCount() + 1) / 2); // ceux de B
        QVERIFY(seen.contains(b.onion));
        m_cut.remove({a.onion, c.onion}); // puis le reste, de A
        c.node->reconnectNow();
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(c, id), content);
        // Et B termine grâce à C, devenu source à son tour
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(b, id), content);
    }

    void fileLimitsAndClearing()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b');
        // Plus de 100 Mo : refusé avant tout envoi (fichier creux, rien n'est écrit)
        const QString big = sourceFile("enorme.bin", {});
        QFile f(big);
        QVERIFY(f.open(QIODevice::ReadWrite) && f.resize(Files::MaxFileBytes + 1));
        f.close();
        QString error;
        QVERIFY(a.node->sendFile(big, {}, {}, &error).isEmpty());
        QVERIFY(error.contains("100 Mo"));

        const QString id = fileId(a.node->sendFile(sourceFile("petit.txt", "contenu")));
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);
        b.node->clearHistory(); // vider la conversation efface aussi les fichiers
        QVERIFY(!b.node->files().has(id));
        QCOMPARE(b.node->fileState(id).kind, GroupNode::FileState::Unknown);
    }

    // ---------------------------------------------------------------- Gouvernance

    void founderIsAdmin()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QVERIFY(!a.node->groupId().isEmpty());
        QTRY_COMPARE(c.node->groupId(), a.node->groupId()); // reçu en passant par B
        QVERIFY(a.node->isAdmin());
        QVERIFY(c.node->isAdmin(a.onion));
        QVERIFY(!b.node->isAdmin());
        QVERIFY(a.node->canGovern());
        QVERIFY(!b.node->canGovern());
        QString error;
        QVERIFY(!b.node->exclude(c.onion, &error)); // un simple membre ne peut pas
        QVERIFY(error.contains("administrateur"));
    }

    void excludedMemberIsCutOff()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        const QByteArray oldSecret = a.store->secret();
        const Invitation oldCode = invitation(a);
        QVERIFY(a.node->exclude(c.onion));
        // C l'apprend (la chaîne le prouve), tout est fermé chez lui
        QTRY_VERIFY(c.system.contains("nous exclus par " + a.nick));
        QVERIFY(!c.store->inGroup());
        QTRY_VERIFY(!b.node->isConnected(c.onion));
        // B reçoit le nouveau secret et oublie C
        QTRY_COMPARE(b.store->secret(), a.store->secret());
        QVERIFY(a.store->secret() != oldSecret);
        QVERIFY(b.system.contains("exclu " + c.nick + " par " + a.nick));
        QVERIFY(!b.store->isMember(c.onion));
        QVERIFY(a.node->excludedMembers().contains(c.onion));

        // C tente de revenir avec son ancien code (ancien secret, encore accepté pour les absents) : refusé
        c.added.clear();
        QCOMPARE(c.node->join(oldCode), GroupNode::JoinResult::Joined);
        c.node->setOnline(c.onion);
        QTRY_VERIFY(c.system.count("nous exclus par " + a.nick) >= 2); // la chaîne lui est remontrée
        QTest::qWait(300);
        QVERIFY(!a.node->isConnected(c.onion) && !b.node->isConnected(c.onion));
        // Et les messages ne lui parviennent plus
        const QString id = Protocol::Message::id(a.node->sendMessage("sans C"));
        QTRY_COMPARE(countId(b.added, id), 1);
        QCOMPARE(countId(c.added, id), 0);
    }

    void absentMemberGetsNewSecret()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        const Invitation oldCode = invitation(a);
        b.node->setOffline();
        QTRY_VERIFY(!a.node->isConnected(b.onion));
        QVERIFY(a.node->renewSecret());
        QTRY_COMPARE(c.store->secret(), a.store->secret());
        QVERIFY(b.store->secret() != a.store->secret());

        // B revient avec l'ancien secret : accepté (membre connu), et reçoit le nouveau
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QTRY_COMPARE(b.store->secret(), a.store->secret());
        QVERIFY(b.system.contains("secret renouvelé par " + a.nick));

        // Un inconnu avec l'ancien code ne rentre plus ; avec un code récent, si
        Peer &d = peer('d'), &e = peer('e');
        QCOMPARE(d.node->join(oldCode), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTest::qWait(400);
        QVERIFY(!a.node->isConnected(d.onion));
        QVERIFY(!a.store->isMember(d.onion));
        QCOMPARE(e.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        e.node->setOnline(e.onion);
        QTRY_VERIFY(linked(a, e));
        QTRY_COMPARE(e.node->groupId(), a.node->groupId());
    }

    void newSecretTravelsThroughRelays()
    {
        // A et C ne peuvent pas se joindre : le nouveau secret passe par B
        m_cut.insert({QString(56, 'a') + ".onion", QString(56, 'c') + ".onion"});
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        c.node->join(invitation(b));
        c.node->setOnline(c.onion);
        QTRY_VERIFY(linked(b, c));
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        QVERIFY(a.node->renewSecret());
        QTRY_COMPARE(c.store->secret(), a.store->secret());
        QTRY_COMPARE(b.store->secret(), a.store->secret());
    }

    void forgedGovernanceIsIgnored()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(b.node->groupId(), a.node->groupId());
        // B fabrique un enregistrement l'excluant A et se nommant administrateur
        const auto genesis = Governance::parse(a.store->governanceRecords().first());
        const QJsonObject coup = Governance::create(b.store->identitySeed(), b.onion, &*genesis, {b.onion},
                                                    {a.onion}, "secret pirate !!", QDateTime::currentMSecsSinceEpoch());
        QJsonArray records{genesis->json, coup};
        b.node->sendTo(c.onion, {{"t", "gov"}, {"records", records}});
        QTest::qWait(200);
        QVERIFY(c.node->isAdmin(a.onion));
        QVERIFY(!c.node->isAdmin(b.onion));
        QVERIFY(c.node->excludedMembers().isEmpty());
        QVERIFY(c.node->isConnected(a.onion));
        // Ni un secret qui ne correspond pas à la chaîne
        const QByteArray before = c.store->secret();
        b.node->sendTo(c.onion, {{"t", "gov-secret"}, {"seq", 0}, {"k", Protocol::toB64("secret pirate !!")}});
        QTest::qWait(100);
        QCOMPARE(c.store->secret(), before);
    }

    void legacyGroupGetsGovernance()
    {
        // Groupe d'une version précédente : pas de fondateur, pas de gouvernance
        Peer &a = peer('a'), &b = peer('b');
        a.store->setSecret(Crypto::randomBytes(16));
        a.node->setOnline(a.onion);
        QVERIFY(a.node->groupId().isEmpty());
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QVERIFY(b.node->canGovern()); // le premier qui agit deviendra administrateur
        QVERIFY(b.node->renewSecret());
        QTRY_COMPARE(a.node->groupId(), b.node->groupId());
        QVERIFY(a.node->isAdmin(b.onion));
        QVERIFY(!a.node->canGovern()); // désormais, seul B le peut
        QTRY_COMPARE(a.store->secret(), b.store->secret());
    }

    void voluntaryLeaveIsAnnounced()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        b.node->leaveGroup();
        QTRY_VERIFY(a.system.contains("parti " + b.nick));
        QTRY_VERIFY(c.system.contains("parti " + b.nick));
        QVERIFY(!a.store->isMember(b.onion));
        // La liste des membres d'un autre ne le réintroduit pas
        c.node->announceNickname();
        QTest::qWait(200);
        QVERIFY(!a.store->isMember(b.onion));
    }

    void governanceReachesNewcomerAfterFounderLeft()
    {
        // Le fondateur parti n'est plus dans la liste des membres : sa clé arrive avec la gouvernance
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(b.node->groupId(), a.node->groupId());
        const QString group = a.node->groupId();
        a.node->leaveGroup();
        QTRY_VERIFY(b.system.contains("parti " + a.nick));
        QTRY_VERIFY(c.system.contains("parti " + a.nick));
        Peer &d = peer('d');
        QCOMPARE(d.node->join(invitation(b)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTRY_VERIFY(linked(b, d));
        QTRY_COMPARE(d.node->groupId(), group);
        QVERIFY(!d.store->isMember(a.onion)); // sa clé sert à vérifier la chaîne, il ne redevient pas membre
    }

    void leaveIsRelayed()
    {
        // A et C ne se joignent pas : C apprend le départ de A par B
        m_cut.insert({peer('a').onion, peer('c').onion});
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        QCOMPARE(b.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QCOMPARE(c.node->join(invitation(b)), GroupNode::JoinResult::Joined);
        c.node->setOnline(c.onion);
        QTRY_VERIFY(linked(b, c));
        QTRY_VERIFY(c.store->isMember(a.onion)); // connu par la liste des membres de B, jamais joint
        QVERIFY(!a.node->isConnected(c.onion));
        a.node->leaveGroup();
        QTRY_VERIFY(c.system.contains("parti " + a.nick));
        QVERIFY(!c.store->isMember(a.onion));
    }

    void leaveReachesPeerStillConnecting()
    {
        // A part quand C est relié à lui, mais avant d'avoir lu le hello de C : pour A, la connexion n'est pas prête
        Peer &a = peer('a'), &c = peer('c');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        bool left = false, readyForA = false;
        QObject scope; // la connexion du signal ne survit pas aux variables du test
        connect(c.node.get(), &GroupNode::peerReady, &scope, [&](const QString &onion) {
            if (left || onion != a.onion)
                return;
            left = true;
            readyForA = a.node->isConnected(c.onion);
            a.node->leaveGroup();
        });
        QCOMPARE(c.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        c.node->setOnline(c.onion);
        QTRY_VERIFY(left);
        QVERIFY(!readyForA);
        QTRY_VERIFY(c.system.contains("parti " + a.nick));
        QVERIFY(!c.store->isMember(a.onion));
    }

    void leaveCountsOnce()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const auto leaveOf = [](Peer &p, const QByteArray &seed, qint64 ts) {
            const QByteArray proof =
                Ed25519::sign(seed, Crypto::pack({"p2pchat-leave-v1", p.onion.toUtf8(), QByteArray::number(ts)}));
            return QJsonObject{{"t", "gov-leave"}, {"a", p.onion}, {"ts", double(ts)}, {"s", Protocol::toB64(proof)}};
        };
        const qint64 ts = QDateTime::currentMSecsSinceEpoch();
        // Signée par un autre que B : refusée, d'où qu'elle vienne
        c.node->sendTo(a.onion, leaveOf(b, c.store->identitySeed(), ts));
        QTest::qWait(200);
        QVERIFY(!a.system.contains("parti " + b.nick));
        // Signée par B, apportée par C : acceptée, et relayée (B l'ignore : c'est la sienne)
        const QJsonObject leave = leaveOf(b, b.store->identitySeed(), ts);
        c.node->sendTo(a.onion, leave);
        QTRY_VERIFY(a.system.contains("parti " + b.nick));
        // B revenu : la même annonce rejouée, ou une plus ancienne, ne le fait pas repartir
        a.store->setDeparted(b.onion, false);
        a.store->mergeMember(b.onion, b.nick, a.onion);
        c.node->sendTo(a.onion, leave);
        c.node->sendTo(a.onion, leaveOf(b, b.store->identitySeed(), ts - 1));
        QTest::qWait(200);
        QCOMPARE(a.system.count("parti " + b.nick), 1);
        QVERIFY(!a.store->hasDeparted(b.onion));
        QVERIFY(a.store->isMember(b.onion));
        // Apportée par B lui-même : il n'était pas revenu, une connexion en cours à son départ venait d'aboutir
        b.node->sendTo(a.onion, leave);
        QTRY_VERIFY(!a.store->isMember(b.onion));
        QVERIFY(a.store->hasDeparted(b.onion));
    }

    void conversationVaultTravelsBetweenMembers()
    {
        // Le coffre partagé de la conversation, par ses vraies connexions (« pw- », cf. passwordsync.h)
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        struct Side
        {
            std::unique_ptr<Passwords::DeviceDirectory> dir;
            std::unique_ptr<Passwords::Store> store;
            std::unique_ptr<Passwords::Sync> sync;
        };
        std::map<char, Side> sides;
        for (auto [name, p] : {std::pair<char, Peer *>{'a', &a}, {'b', &b}, {'c', &c}}) {
            Side &side = sides[name];
            const QString onion = p->onion;
            GroupStore *store = p->store.get();
            GroupNode *node = p->node.get();
            side.dir = std::make_unique<Passwords::DeviceDirectory>(
                *store, [onion] { return onion; },
                [store, node](const QString &g) { return g == node->groupId() ? store : nullptr; },
                [node] { return QStringList{node->groupId()}; });
            side.store = std::make_unique<Passwords::Store>(m_dir->filePath(QStringLiteral("pw-%1.json").arg(name)),
                                                            *side.dir, 10);
            side.sync = std::make_unique<Passwords::Sync>(*side.store, *node);
        }
        const QString group = a.node->groupId();
        Passwords::Store &sa = *sides['a'].store, &sb = *sides['b'].store, &sc = *sides['c'].store;
        QVERIFY(sa.setMasterPassword("alice"));
        QVERIFY(sa.createVault(group));
        Passwords::Entry wifi;
        wifi.title = "Wifi";
        wifi.password = "maison";
        QVERIFY(sa.put(group, wifi));
        QVERIFY(sb.setMasterPassword("bob")); // sa clé de poste annoncée : A lui remet celle du coffre
        QTRY_COMPARE(sb.entries(group).size(), 1);
        QCOMPARE(sb.entries(group).first().password, QString("maison"));
        QVERIFY(sc.setMasterPassword("carole"));
        QTRY_COMPARE(sc.entries(group).size(), 1);

        // C quitte la conversation : la clé change, la suite ne lui parvient plus
        c.node->leaveGroup();
        QTRY_VERIFY(!a.store->isMember(c.onion));
        wifi.password = "changé";
        QVERIFY(sa.put(group, wifi));
        QTRY_COMPARE(sb.entries(group).first().password, QString("changé"));
        QTest::qWait(200);
        QVERIFY(sc.entries(group).isEmpty() || sc.entries(group).first().password == "maison");
        sides.clear(); // avant les groupes
    }

    // ---------------------------------------------------------------- Plusieurs conversations

    void messagesAreEditedAndDeleted()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QJsonObject msg = a.node->sendMessage("Rendez-vous à 18 h");
        const QString id = Protocol::Message::id(msg);
        QTRY_COMPARE(countId(b.added, id), 1);
        QVERIFY(a.node->canEdit(id));
        QVERIFY(!b.node->canEdit(id)); // pas le sien
        QVERIFY(!b.node->editMessage(id, "Piraté"));

        QVERIFY(a.node->editMessage(id, "Rendez-vous à 19 h"));
        QTRY_VERIFY(b.node->latestEdit(b.node->storedMessage(id)).has_value());
        QCOMPARE(b.node->latestEdit(b.node->storedMessage(id))->text, QString("Rendez-vous à 19 h"));
        QTRY_VERIFY(c.node->latestEdit(c.node->storedMessage(id)).has_value());

        // Une « modification » signée par B ne compte pas : seule celle de l'auteur du message
        b.node->sendTo(c.onion, Edits::create(b.store->identitySeed(), b.onion, id, "Faux", false,
                                              QDateTime::currentMSecsSinceEpoch() + 1000));
        QTest::qWait(150);
        QCOMPARE(c.node->latestEdit(c.node->storedMessage(id))->text, QString("Rendez-vous à 19 h"));

        // Suppression, définitive ; C, absent, la reçoit à son retour
        c.node->setOffline();
        QTRY_VERIFY(!a.node->isConnected(c.onion));
        QVERIFY(a.node->deleteMessage(id));
        QVERIFY(!a.node->canEdit(id));
        QVERIFY(!a.node->editMessage(id, "Revenu"));
        QTRY_VERIFY(b.node->latestEdit(b.node->storedMessage(id))->deleted);
        c.node->setOnline(c.onion);
        QTRY_VERIFY(c.node->latestEdit(c.node->storedMessage(id))->deleted);

        // Conservé dans l'historique : après redémarrage, toujours supprimé
        start(c, 'c');
        c.node->loadHistory();
        QVERIFY(c.node->latestEdit(c.node->storedMessage(id))->deleted);
    }

    void adminsModerateMessages()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        const QString fromB = Protocol::Message::id(b.node->sendMessage("Message de B"));
        const QString fromA = Protocol::Message::id(a.node->sendMessage("Message de A"));
        QTRY_COMPARE(countId(c.added, fromB), 1);
        QTRY_COMPARE(countId(c.added, fromA), 1);
        QTRY_COMPARE(countId(a.added, fromB), 1);

        // A, administrateur, modère le message de B ; C, simple membre, ne peut pas toucher à celui de A
        QVERIFY(a.node->canEdit(fromB));
        QVERIFY(!c.node->canEdit(fromA));
        QVERIFY(a.node->deleteMessage(fromB));
        QTRY_VERIFY(c.node->latestEdit(c.node->storedMessage(fromB)).has_value());
        const auto l = c.node->latestEdit(c.node->storedMessage(fromB));
        QVERIFY(l->deleted);
        QCOMPARE(l->author, a.onion);
        QTRY_VERIFY(b.node->latestEdit(b.node->storedMessage(fromB)).has_value()); // chez l'auteur aussi

        // Une « modération » signée par C (pas administrateur) ne compte pas
        QJsonObject byC = Edits::create(c.store->identitySeed(), c.onion, fromA, {}, true,
                                        QDateTime::currentMSecsSinceEpoch());
        Protocol::Message::bindToGroup(byC, c.store->identitySeed(), c.node->groupId());
        c.node->sendTo(b.onion, byC);
        QTest::qWait(150);
        QVERIFY(!b.node->latestEdit(b.node->storedMessage(fromA)).has_value());
        // … jusqu'à ce que C soit nommé : ses modérations reçues avant comptent alors
        QVERIFY(a.node->setAdmin(c.onion, true));
        QTRY_VERIFY(b.node->latestEdit(b.node->storedMessage(fromA)).has_value());
    }

    void formerAdminKeepsOnlyEarlierModeration()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        QVERIFY(a.node->setAdmin(b.onion, true));
        QTRY_VERIFY(c.node->admins().contains(b.onion));
        const QString before = Protocol::Message::id(c.node->sendMessage("Posté quand B administrait"));
        QTRY_COMPARE(countId(a.added, before), 1);
        QTest::qWait(5); // le retrait est strictement plus récent
        QVERIFY(a.node->setAdmin(b.onion, false));
        QTRY_VERIFY(!c.node->admins().contains(b.onion));
        QTest::qWait(5);
        const QString after = Protocol::Message::id(c.node->sendMessage("Posté après son retrait"));
        QTRY_COMPARE(countId(a.added, after), 1);

        // B, retiré, supprime les deux : seule compte la suppression du message posté quand il administrait
        auto erase = [&](const QString &id) {
            QJsonObject e = Edits::create(b.store->identitySeed(), b.onion, id, {}, true,
                                          QDateTime::currentMSecsSinceEpoch());
            Protocol::Message::bindToGroup(e, b.store->identitySeed(), b.node->groupId());
            b.node->sendTo(a.onion, e);
        };
        erase(before);
        erase(after);
        QTRY_VERIFY(a.node->latestEdit(a.node->storedMessage(before)).has_value());
        QTest::qWait(150);
        QVERIFY(!a.node->latestEdit(a.node->storedMessage(after)).has_value());
    }

    void recordsStayInTheirConversation()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b');
        QTRY_VERIFY(!b.node->groupId().isEmpty());
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        // Messages de B bien signés, mais liés à une autre conversation, ou dont on a retiré le lien
        QJsonObject foreign = Protocol::Message::create(b.store->identitySeed(), b.onion, b.nick, "ailleurs", now);
        Protocol::Message::bindToGroup(foreign, b.store->identitySeed(), QString(64, 'f'));
        const QJsonObject stripped = Protocol::Message::create(b.store->identitySeed(), b.onion, b.nick, "sans lien", now);
        // Daté d'avant que B ne lie ses messages (version précédente) : accepté sans lien
        const QJsonObject old = Protocol::Message::create(b.store->identitySeed(), b.onion, b.nick, "ancien",
                                                          a.store->boundSince(b.onion) - 60000);
        QVERIFY(a.store->boundSince(b.onion) > 0);
        b.node->sendTo(a.onion, foreign);
        b.node->sendTo(a.onion, stripped);
        b.node->sendTo(a.onion, {{"t", "sync"}, {"m", QJsonArray{foreign, stripped}}});
        b.node->sendTo(a.onion, old);
        const QString ok = Protocol::Message::id(b.node->sendMessage("Ici"));
        QTRY_COMPARE(countId(a.added, ok), 1);
        QTRY_COMPARE(countId(a.added, Protocol::Message::id(old)), 1);
        QCOMPARE(countId(a.added, Protocol::Message::id(foreign)), 0);
        QCOMPARE(countId(a.added, Protocol::Message::id(stripped)), 0);
        QVERIFY(a.system.contains("message falsifié " + b.nick));
    }

    // Tout juste entré, avant d'avoir reçu la gouvernance : ses messages sont déjà liés à la conversation
    // (sinon refusés par ceux qui l'ont vu se connecter, cf. GroupStore::noteBound)
    void firstMessagesAreBoundBeforeGovernance()
    {
        Peer &a = peer('a'), &b = peer('b');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        QVERIFY(!a.node->groupId().isEmpty());
        QCOMPARE(b.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        b.node->setOnline(b.onion);
        QVERIFY(b.node->groupId().isEmpty()); // la chaîne n'est pas encore arrivée
        const QJsonObject sent = b.node->sendMessage("Tout de suite");
        QCOMPARE(Protocol::Message::groupBinding(sent, b.store->identityKey(), a.node->groupId()),
                 Protocol::Message::Binding::Bound);
        QTRY_COMPARE(countId(a.added, Protocol::Message::id(sent)), 1);
    }

    void previousVersionGetsNoEdits()
    {
        Peer &a = peer('a'), &b = peer('b');
        b.node->setAdvertisedVersion(12);
        a.node->createGroup();
        a.node->setOnline(a.onion);
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        const QString id = Protocol::Message::id(a.node->sendMessage("Bonjour"));
        QTRY_COMPARE(countId(b.added, id), 1);
        QVERIFY(a.node->editMessage(id, "Bonjour à tous"));
        QTest::qWait(200);
        QVERIFY(!b.node->latestEdit(b.node->storedMessage(id)).has_value()); // il ne saurait pas l'afficher
    }

    void adminsAreNamedAndRemoved()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        QString error;
        QVERIFY(!b.node->setAdmin(c.onion, true, &error)); // pas administrateur
        QVERIFY(!a.node->setAdmin(a.onion, false, &error)); // le dernier
        QVERIFY(error.contains("au moins un"));
        QVERIFY(!a.node->setAdmin(QString(56, 'z') + ".onion", true, &error)); // inconnu

        // A nomme B : sans nouveau secret
        const QByteArray secret = a.store->secret();
        QVERIFY(a.node->setAdmin(b.onion, true));
        QTRY_VERIFY(c.node->isAdmin(b.onion));
        QTRY_VERIFY(b.node->canGovern());
        QCOMPARE(a.store->secret(), secret);
        QCOMPARE(c.store->secret(), secret);
        QVERIFY(c.system.contains("admin " + b.nick + " par " + a.nick));
        QVERIFY(!c.system.contains("secret renouvelé par " + a.nick));

        // B retire A, qui ne peut plus rien ; B, seul administrateur, ne peut pas partir
        QVERIFY(b.node->setAdmin(a.onion, false));
        QTRY_VERIFY(!a.node->isAdmin());
        QVERIFY(!a.node->canGovern());
        QVERIFY(!a.node->setAdmin(c.onion, true, &error));
        QTRY_VERIFY(c.system.contains("plus admin " + a.nick + " par " + b.nick));
        QVERIFY(!b.node->setAdmin(b.onion, false, &error));

        // Un administrateur exclu perd son rôle
        QVERIFY(b.node->setAdmin(c.onion, true));
        QTRY_VERIFY(a.node->isAdmin(c.onion));
        QVERIFY(b.node->exclude(c.onion));
        QTRY_VERIFY(!a.node->isAdmin(c.onion));
        QCOMPARE(a.node->admins(), QStringList{b.onion});
    }

    void sharedNameFromAdmin()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        const QString group = a.node->groupId();
        QString error;
        QVERIFY(!b.node->setSharedName("Coup d'État", &error)); // pas administrateur
        QVERIFY(a.node->setSharedName("Les amis"));
        QTRY_COMPARE(b.node->sharedName(), QString("Les amis"));
        QTRY_COMPARE(c.node->sharedName(), QString("Les amis"));
        QVERIFY(c.system.contains("nom Les amis par " + a.nick));

        // Signé par un simple membre, ou plus ancien : ignoré
        const qint64 later = QDateTime::currentMSecsSinceEpoch() + 100000;
        b.node->sendTo(c.onion, Governance::createName(b.store->identitySeed(), b.onion, group, "Pirate", later));
        a.node->sendTo(c.onion, Governance::createName(a.store->identitySeed(), a.onion, group, "Ancien", 1));
        // Signature d'un autre groupe
        a.node->sendTo(c.onion,
                       Governance::createName(a.store->identitySeed(), a.onion, QString(64, 'e'), "Ailleurs", later));
        QTest::qWait(200);
        QCOMPARE(c.node->sharedName(), QString("Les amis"));

        // Un nouveau venu le reçoit en se connectant
        Peer &d = peer('d');
        QCOMPARE(d.node->join(invitation(c)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTRY_COMPARE(d.node->sharedName(), QString("Les amis"));
    }

    void avatarsAreShared()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QImage img(Avatar::Side, Avatar::Side, QImage::Format_RGB32);
        img.fill(Qt::red);
        const QByteArray jpeg = Avatar::fromImage(img);
        QSignalSpy changedAtC(c.node.get(), &GroupNode::avatarChanged);
        a.store->setOwnAvatar(jpeg, 5000);
        a.node->publishAvatar();
        QTRY_COMPARE(Avatar::image(b.store->avatarRecord(a.onion)), jpeg);
        QTRY_COMPARE(Avatar::image(c.store->avatarRecord(a.onion)), jpeg);
        QTRY_COMPARE(changedAtC.count(), 1); // une seule fois, malgré le relais par B
        QTest::qWait(100);
        QCOMPARE(changedAtC.count(), 1);

        // Signé par un autre membre, plus ancien, ou d'un inconnu : ignoré
        QImage other(Avatar::Side, Avatar::Side, QImage::Format_RGB32);
        other.fill(Qt::black);
        const QByteArray pirate = Avatar::fromImage(other);
        b.node->sendTo(c.onion, Avatar::create(b.store->identitySeed(), a.onion, pirate, 9000));
        a.node->sendTo(c.onion, Avatar::create(a.store->identitySeed(), a.onion, pirate, 1000));
        const QString stranger = QString(56, 'z') + ".onion";
        b.node->sendTo(c.onion, Avatar::create(Ed25519::generateSeed(), stranger, pirate, 9000));
        QTest::qWait(200);
        QCOMPARE(Avatar::image(c.store->avatarRecord(a.onion)), jpeg);
        QVERIFY(c.store->avatarRecord(stranger).isEmpty());

        // Un nouveau venu le reçoit en se connectant
        Peer &d = peer('d');
        QCOMPARE(d.node->join(invitation(c)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTRY_COMPARE(Avatar::image(d.store->avatarRecord(a.onion)), jpeg);

        // Retiré : les autres l'oublient
        a.store->setOwnAvatar({}, 6000);
        a.node->publishAvatar();
        QTRY_COMPARE(Avatar::timestamp(c.store->avatarRecord(a.onion)), qint64(6000));
        QVERIFY(Avatar::image(c.store->avatarRecord(a.onion)).isEmpty());
        QTRY_COMPARE(Avatar::timestamp(d.store->avatarRecord(a.onion)), qint64(6000));
    }

    void conversationAvatarFromAdmin()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        const QString group = a.node->groupId();
        QImage img(Avatar::Side, Avatar::Side, QImage::Format_RGB32);
        img.fill(Qt::blue);
        const QByteArray jpeg = Avatar::fromImage(img);
        QString error;
        QVERIFY(!b.node->setConversationAvatar(jpeg, &error)); // pas administrateur
        QVERIFY(!error.isEmpty());
        QSignalSpy changedAtC(c.node.get(), &GroupNode::conversationAvatarChanged);
        QVERIFY(a.node->setConversationAvatar(jpeg));
        QTRY_COMPARE(b.node->conversationAvatar(), jpeg);
        QTRY_COMPARE(c.node->conversationAvatar(), jpeg);
        QTRY_COMPARE(changedAtC.count(), 1);
        QCOMPARE(changedAtC.at(0).at(0).toBool(), false);
        QCOMPARE(changedAtC.at(0).at(1).toString(), a.nick);

        // Signé par un simple membre, plus ancien, ou pour un autre groupe : ignoré
        const QByteArray pirate = Avatar::fromImage(QImage(50, 50, QImage::Format_RGB32));
        const qint64 later = QDateTime::currentMSecsSinceEpoch() + 100000;
        b.node->sendTo(c.onion, Avatar::createForConversation(b.store->identitySeed(), b.onion, group, pirate, later));
        a.node->sendTo(c.onion, Avatar::createForConversation(a.store->identitySeed(), a.onion, group, pirate, 1));
        a.node->sendTo(c.onion,
                       Avatar::createForConversation(a.store->identitySeed(), a.onion, QString(64, 'e'), pirate, later));
        QTest::qWait(200);
        QCOMPARE(c.node->conversationAvatar(), jpeg);

        // Un nouveau venu le reçoit en se connectant
        Peer &d = peer('d');
        QCOMPARE(d.node->join(invitation(c)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTRY_COMPARE(d.node->conversationAvatar(), jpeg);

        // Retiré : chez tous ; et oublié en quittant le groupe
        QVERIFY(a.node->setConversationAvatar({}));
        QTRY_VERIFY(c.node->conversationAvatar().isEmpty());
        QTRY_VERIFY(d.node->conversationAvatar().isEmpty());
        QVERIFY(a.node->setConversationAvatar(jpeg));
        QTRY_COMPARE(c.node->conversationAvatar(), jpeg);
        c.node->leaveGroup();
        QVERIFY(c.node->conversationAvatar().isEmpty());
    }

    // Un appel raté attend 10 s avant le suivant ; « Se reconnecter maintenant » et un retour du réseau
    // n'attendent pas
    void reconnectNowSkipsTheDelay()
    {
        Peer &a = peer('a'), &b = peer('b');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        m_cut.insert({a.onion, b.onion}); // A injoignable pour l'instant
        QCOMPARE(b.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        b.node->setOnline(b.onion);
        QTRY_VERIFY(!b.node->lastError(a.onion).isEmpty()); // premier appel raté
        m_cut.clear();
        QTest::qWait(600); // plusieurs tics du rappel (200 ms) : il attend toujours
        QVERIFY(!linked(a, b));
        b.node->reconnectNow();
        QTRY_VERIFY(linked(a, b));
        QVERIFY(b.node->lastError(a.onion).isEmpty());

        // Même chose quand le réseau revient (retrySoon)
        Peer &c = peer('c');
        m_cut.insert({b.onion, c.onion});
        m_cut.insert({a.onion, c.onion});
        QCOMPARE(c.node->join(invitation(b)), GroupNode::JoinResult::Joined);
        c.node->setOnline(c.onion);
        QTRY_VERIFY(!c.node->lastError(b.onion).isEmpty());
        m_cut.clear();
        QTest::qWait(600);
        QVERIFY(!linked(b, c));
        c.node->retrySoon();
        QTRY_VERIFY(linked(b, c));
    }

    // Sortie de veille : le tic de surveillance arrive très en retard. Courte pause : les liens restent.
    // Longue : les autres nous ont fermé la porte entre-temps, on rouvre tout sans attendre.
    void wakeFromSleep()
    {
        m_timing.wakeTickMs = 50;
        m_timing.wakeGapMs = 300;
        m_timing.sleepKillsLinksMs = 1000;
        Peer &a = peer('a'), &b = peer('b');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        QCOMPARE(b.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QSignalSpy lost(a.node.get(), &GroupNode::peerLost);

        QThread::msleep(500); // « veille » courte : boucle d'événements bloquée
        QTest::qWait(300);
        QCOMPARE(lost.count(), 0);
        QVERIFY(linked(a, b));

        QThread::msleep(1300); // longue : liens fermés puis rouverts
        QTRY_VERIFY(lost.count() >= 1);
        QTRY_VERIFY(linked(a, b));
        QVERIFY(!a.system.contains("hors ligne " + b.nick)); // revenu dans le délai de grâce : rien d'annoncé
    }

    void downloadCanBeCancelled()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b');
        const QByteArray content = Crypto::randomBytes(int(Files::AutoDownloadBytes) + 1024 * 1024);
        QString error;
        const QString id = fileId(a.node->sendFile(sourceFile("gros.bin", content), {}, {}, &error));
        QVERIFY2(!id.isEmpty(), qPrintable(error));
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::NotDownloaded); // trop gros : à la demande
        b.node->download(id);
        QVERIFY(b.node->fileState(id).kind != GroupNode::FileState::NotDownloaded);
        b.node->cancelDownload(id);
        QCOMPARE(b.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);
        QVERIFY(!b.node->files().has(id)); // rien de gardé
        QTest::qWait(300); // les morceaux encore en route sont ignorés
        QCOMPARE(b.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);
        b.node->cancelDownload(id); // sans effet
        b.node->download(id); // et on peut le reprendre
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(b, id), content);
    }

    // Un membre qui annonçait le fichier ne l'a plus : il répond qu'il ne l'a pas, et on attend une autre source
    void sourceThatLostTheFile()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        const QByteArray content = Crypto::randomBytes(int(Files::AutoDownloadBytes) + 1024 * 1024);
        QString error;
        const QString id = fileId(a.node->sendFile(sourceFile("gros.bin", content), {}, {}, &error));
        QVERIFY2(!id.isEmpty(), qPrintable(error));
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);
        c.node->download(id);
        QTRY_COMPARE(c.node->fileState(id).kind, GroupNode::FileState::Complete);
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::NotDownloaded);

        // B ne joint plus que C, qui a perdu le fichier (sans le dire) ; A est injoignable
        m_cut.insert({a.onion, b.onion});
        b.node->closeAll();
        c.node->files().remove(id);
        QTRY_VERIFY(linked(b, c));
        QVERIFY(!b.node->isConnected(a.onion));
        b.node->download(id);
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Waiting); // aucune source
        QVERIFY(b.node->fileState(id).sources.isEmpty());

        // A redevient joignable : il prend le relais
        m_cut.clear();
        b.node->reconnectNow();
        QTRY_COMPARE(b.node->fileState(id).kind, GroupNode::FileState::Complete);
        QCOMPARE(contentOf(b, id), content);
    }

    // Postes liés : A utilise deux postes (a et e), qui partagent sa clé de personne
    void linkedDevicesAreOnePerson()
    {
        Peer &a = peer('a'), &b = peer('b'), &e = peer('e');
        e.store->setPersonSeed(a.store->personSeed(), a.store->personSince());
        e.store->setNickname(a.nick);
        a.node->createGroup();
        a.node->setOnline(a.onion);
        QCOMPARE(b.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QCOMPARE(e.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        e.node->setOnline(e.onion);
        QTRY_VERIFY(linked(a, e));
        QTRY_VERIFY(linked(b, e));

        // Chacun relie les postes de A à sa personne
        QTRY_COMPARE(b.store->personOf(a.onion), a.store->personKey());
        QTRY_COMPARE(b.store->personOf(e.onion), a.store->personKey());
        QTRY_VERIFY(a.store->isMyDevice(e.onion));
        QTRY_VERIFY(e.store->isMyDevice(a.onion));
        QVERIFY(!a.store->isMyDevice(b.onion));
        QVERIFY(!b.store->isMyDevice(a.onion));
        QCOMPARE(b.store->personOf(b.onion), QByteArray()); // pas de certificat pour soi-même

        // Écrit sur e : « de nous » pour a (vérifié avec la clé du poste e), pas pour b
        const QJsonObject sent = e.node->sendMessage("Depuis mon autre poste");
        const QString id = Protocol::Message::id(sent);
        QTRY_COMPARE(countId(a.added, id), 1);
        QTRY_COMPARE(countId(b.added, id), 1);
        QVERIFY(a.node->isFromMe(id));
        QVERIFY(!a.node->isMine(id)); // pas écrit sur ce poste-ci
        QVERIFY(e.node->isFromMe(id) && e.node->isMine(id));
        QVERIFY(!b.node->isFromMe(id));

        // B réclame le poste a pour sa propre personne : refusé (il n'a pas la clé de ce poste)
        const qint64 later = QDateTime::currentMSecsSinceEpoch() + 100000;
        b.node->sendTo(e.onion, {{"t", "devices"},
                                 {"c", QJsonArray{Person::createCertificate(b.store->personSeed(), b.store->identitySeed(),
                                                                            a.onion, later)}}});
        // Un poste ne change pas de personne, même avec un certificat valable (signé par a lui-même)
        a.node->sendTo(b.onion, {{"t", "devices"},
                                 {"c", QJsonArray{Person::createCertificate(Ed25519::generateSeed(),
                                                                            a.store->identitySeed(), a.onion, later)}}});
        QTRY_VERIFY(b.system.contains("identité refusée " + a.nick));
        QTest::qWait(200);
        QCOMPARE(e.store->personOf(a.onion), a.store->personKey());
        QCOMPARE(b.store->personOf(a.onion), a.store->personKey());
    }

private:
    // Liaison d'un poste (cf. devicelink.h) : code à usage unique, personne, profil, conversations, historique
    struct Linking
    {
        std::unique_ptr<DeviceLink::Host> host;
        std::unique_ptr<Switchboard> board;
        std::unique_ptr<DeviceLink::Guest> guest;
        std::unique_ptr<QSignalSpy> guestLinked, guestFailed, hostLinked, hostRefused;
    };
    Linking startLinking(Peer &host, Peer &guest, const QString &name = {}, qint64 validityMs = 60000,
                         const std::function<void(DeviceLink::Code &)> &alter = {})
    {
        Linking l;
        GroupNode *node = host.node.get();
        l.host = std::make_unique<DeviceLink::Host>(
            *host.store, host.onion, QStringList{"Kyxar", "p2pchat"},
            [node, name](const QString &onion, const QByteArray &key) {
                DeviceLink::Offer offer;
                if (const auto inv = node->invitationForMyDevice(onion, key))
                    offer.conversations.append({*inv, name});
                return offer;
            },
            validityMs);
        l.board = std::make_unique<Switchboard>();
        if (!l.board->listen())
            qWarning("écoute impossible");
        l.board->add(host.node.get()); // comme dans l'application : la liaison passe après les conversations
        l.board->setLinkHost(l.host.get());
        if (validityMs < 100)
            QTest::qWait(int(validityMs) + 50); // expiré avant l'arrivée du nouveau poste
        auto *s = new QTcpSocket;
        s->setProxy(QNetworkProxy::NoProxy);
        s->connectToHost(QHostAddress::LocalHost, l.board->port());
        DeviceLink::Code code = l.host->code();
        if (alter)
            alter(code);
        l.guest = std::make_unique<DeviceLink::Guest>(*guest.store, guest.onion, code, s);
        l.guestLinked = std::make_unique<QSignalSpy>(l.guest.get(), &DeviceLink::Guest::linked);
        l.guestFailed = std::make_unique<QSignalSpy>(l.guest.get(), &DeviceLink::Guest::failed);
        l.hostLinked = std::make_unique<QSignalSpy>(l.host.get(), &DeviceLink::Host::linked);
        l.hostRefused = std::make_unique<QSignalSpy>(l.host.get(), &DeviceLink::Host::refused);
        return l;
    }

private slots:
    void linkingADevice()
    {
        Peer &a = peer('a'), &b = peer('b'), &e = peer('e');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QTRY_VERIFY(a.store->personAnnounced()); // certificat montré à b : a ne pourra plus être lié ailleurs
        const QString before = Protocol::Message::id(b.node->sendMessage("Avant la liaison"));
        QTRY_COMPARE(countId(a.added, before), 1);
        QImage red(20, 20, QImage::Format_RGB32);
        red.fill(Qt::red);
        const QByteArray avatar = Avatar::fromImage(red);
        a.store->setOwnAvatar(avatar, 4242);

        QVERIFY(!e.store->personAnnounced());
        Linking l = startLinking(a, e, "Chez nous");
        QTRY_COMPARE(l.guestLinked->count(), 1);
        QCOMPARE(l.guestFailed->count(), 0);
        QCOMPARE(l.hostLinked->count(), 1);
        QCOMPARE(l.hostLinked->at(0).at(0).toString(), e.onion);
        QVERIFY(!l.host->isActive()); // usage unique
        {
            Peer &f = peer('f');
            auto *s = new QTcpSocket;
            s->setProxy(QNetworkProxy::NoProxy);
            s->connectToHost(QHostAddress::LocalHost, l.board->port());
            DeviceLink::Guest again(*f.store, f.onion, l.host->code(), s);
            QSignalSpy failed(&again, &DeviceLink::Guest::failed);
            QTRY_COMPARE(failed.count(), 1);
            QVERIFY(f.store->personKey() != a.store->personKey());
        }

        // Même personne, même pseudo, même avatar ; chacun sait l'autre « à nous »
        QCOMPARE(e.store->personKey(), a.store->personKey());
        QCOMPARE(e.store->nickname(), a.nick);
        QCOMPARE(e.store->ownAvatar(), avatar);
        QCOMPARE(e.store->ownAvatarTime(), qint64(4242));
        // Parrainé par a (cf. Person::vouch) : chez a, et dans le certificat que e présentera
        QCOMPARE(Person::voucher(a.store->certificate(e.onion)), a.onion);
        QCOMPARE(Person::voucher(e.store->ownCertificate()), a.onion);
        QVERIFY(Person::verifyVouch(e.store->ownCertificate(), a.store->identityKey()));
        QVERIFY(a.store->isMyDevice(e.onion));
        const auto profile = l.guestLinked->at(0).at(0).value<DeviceLink::Profile>();
        QCOMPARE(profile.words, QStringList({"Kyxar", "p2pchat"}));
        const auto conversations = l.guestLinked->at(0).at(1).value<DeviceLink::Offer>().conversations;
        QCOMPARE(conversations.size(), 1);
        QCOMPARE(conversations.first().name, QString("Chez nous"));

        // Le nouveau poste rejoint la conversation et reçoit l'historique d'avant la liaison
        QCOMPARE(e.node->join(conversations.first().invitation), GroupNode::JoinResult::Joined);
        e.node->setOnline(e.onion);
        QTRY_VERIFY(linked(a, e));
        QTRY_VERIFY(linked(b, e));
        QTRY_COMPARE(countId(e.added, before), 1);
        QTRY_VERIFY(e.store->isMyDevice(a.onion));
        QTRY_COMPARE(b.store->personOf(e.onion), a.store->personKey()); // b : un des postes de A
        const QString after = Protocol::Message::id(e.node->sendMessage("Depuis le nouveau poste"));
        QTRY_COMPARE(countId(a.added, after), 1);
        QVERIFY(a.node->isFromMe(after));

        // Jeux : nos deux postes sont un seul joueur, chez nous comme chez les autres
        QCOMPARE(a.node->playerOf(e.onion), a.node->playerOf(a.onion));
        QCOMPARE(e.node->playerOf(a.onion), e.node->playerOf(e.onion));
        QCOMPARE(b.node->playerOf(e.onion), b.node->playerOf(a.onion));
        QVERIFY(b.node->playerOf(b.onion) != b.node->playerOf(a.onion));
        QCOMPARE(a.node->playerCount(), 2); // A (deux postes) et B
        QCOMPARE(b.node->playerCount(), 2);
        QCOMPARE(e.node->playerCount(), 2);
    }

    void linkingRefusals()
    {
        Peer &a = peer('a'), &b = peer('b'), &e = peer('e'), &f = peer('f');
        a.node->createGroup();
        a.node->setOnline(a.onion);

        // Mauvais secret : la connexion échoue, rien n'est transmis
        Linking wrong = startLinking(a, e, {}, 60000, [](DeviceLink::Code &c) { c.secret = Crypto::randomBytes(32); });
        QTRY_COMPARE(wrong.guestFailed->count(), 1);
        QCOMPARE(wrong.hostLinked->count(), 0);
        QVERIFY(e.store->personKey() != a.store->personKey());

        // Code expiré : la connexion n'est plus acceptée
        Linking expired = startLinking(a, e, {}, 1);
        QTRY_COMPARE(expired.guestFailed->count(), 1);
        QVERIFY(e.store->personKey() != a.store->personKey());

        // Poste déjà présenté sous sa propre identité (b, membre de la conversation) : il refuse lui-même
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QTRY_VERIFY(b.store->personAnnounced());
        const QByteArray bPerson = b.store->personKey();
        // L'hôte le connaît comme quelqu'un d'autre : il refuse avant de rien envoyer
        Linking known = startLinking(a, b);
        QTRY_COMPARE(known.guestFailed->count(), 1);
        QCOMPARE(known.hostRefused->count(), 1);
        QCOMPARE(known.hostRefused->at(0).at(0).toString(), QString("ce poste est déjà connu comme celui de quelqu'un d'autre"));
        // Un hôte qui ne le connaît pas : c'est b qui refuse
        Linking announced = startLinking(f, b);
        QTRY_COMPARE(announced.guestFailed->count(), 1);
        QTRY_COMPARE(announced.hostRefused->count(), 1);
        QVERIFY(announced.guestFailed->at(0).at(0).toString().contains("propre identité"));
        QCOMPARE(announced.hostLinked->count(), 0);
        QCOMPARE(b.store->personKey(), bPerson);
        QVERIFY(!a.store->isMyDevice(b.onion));

        // Clé du code différente de celle du poste joint : un autre poste se fait passer pour l'hôte
        Linking forgedLink = startLinking(f, e, {}, 60000, [&](DeviceLink::Code &c) {
            c.onion = a.onion;
            c.identityKey = a.store->identityKey();
        });
        QTRY_COMPARE(forgedLink.guestFailed->count(), 1);
        QCOMPARE(forgedLink.guestFailed->at(0).at(0).toString(), QString("le poste joint n'est pas celui du code"));
        QCOMPARE(forgedLink.hostLinked->count(), 0);
        QVERIFY(e.store->personKey() != f.store->personKey());

        // Poste délié auparavant : définitif, l'hôte refuse
        a.store->setRevocation(e.onion, Person::createRevocation(a.store->personSeed(), e.onion, 1));
        Linking revoked = startLinking(a, e);
        QTRY_COMPARE(revoked.hostRefused->count(), 1);
        QCOMPARE(revoked.hostRefused->at(0).at(0).toString(),
                 QString("ce poste a été délié de votre compte : il ne peut plus y être lié"));
        QTRY_COMPARE(revoked.guestFailed->count(), 1);
        QVERIFY(e.store->personKey() != a.store->personKey());
    }

    // Deux postes présentent le même code au même moment : un seul reçoit la personne, l'autre est refusé
    void linkingCodeUsedTwiceAtOnce()
    {
        Peer &a = peer('a'), &e = peer('e'), &f = peer('f');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        Linking l = startLinking(a, e);
        auto *s = new QTcpSocket; // lancé avant que la première liaison n'ait abouti
        s->setProxy(QNetworkProxy::NoProxy);
        s->connectToHost(QHostAddress::LocalHost, l.board->port());
        DeviceLink::Guest rival(*f.store, f.onion, l.host->code(), s);
        QSignalSpy rivalLinked(&rival, &DeviceLink::Guest::linked), rivalFailed(&rival, &DeviceLink::Guest::failed);
        QTRY_COMPARE(l.guestLinked->count() + rivalLinked.count(), 1);
        QTRY_COMPARE(l.guestFailed->count() + rivalFailed.count(), 1);
        QTest::qWait(300); // rien de plus ne vient
        QCOMPARE(l.hostLinked->count(), 1);
        QCOMPARE(l.guestLinked->count() + rivalLinked.count(), 1);
        const bool eWon = l.guestLinked->count() == 1;
        Peer &winner = eWon ? e : f, &loser = eWon ? f : e;
        QCOMPARE(winner.store->personKey(), a.store->personKey());
        QVERIFY(loser.store->personKey() != a.store->personKey());
        QVERIFY(a.store->isMyDevice(winner.onion));
        QVERIFY(!a.store->isMyDevice(loser.onion));
    }

    // Liaison interrompue après l'envoi de la personne (avant le certificat) : le code ne resservira pas
    void interruptedLinkingSpendsTheCode()
    {
        Peer &a = peer('a'), &f = peer('f'), &g = peer('g');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        DeviceLink::Host host(*a.store, a.onion, {}, {}, 60000);
        Switchboard board;
        QVERIFY(board.listen());
        board.add(a.node.get());
        board.setLinkHost(&host);
        // Un poste qui reçoit l'offre puis disparaît (fermé, plantage…) sans envoyer son certificat
        auto *s = new QTcpSocket;
        s->setProxy(QNetworkProxy::NoProxy);
        s->connectToHost(QHostAddress::LocalHost, board.port());
        auto *raw = new PeerConnection(s, true, host.code().secret, f.nick, f.onion, f.store->identitySeed(), this);
        QSignalSpy refused(&host, &DeviceLink::Host::refused);
        bool offered = false;
        connect(raw, &PeerConnection::received, this, [&offered, raw](const QJsonObject &o) {
            if (o.value("t").toString() == "link-offer") {
                offered = true;
                raw->close();
            }
        });
        QTRY_VERIFY(offered);
        QTRY_COMPARE(refused.count(), 1);
        QCOMPARE(refused.at(0).at(0).toString(), QString("liaison interrompue"));
        QVERIFY(!host.isActive());

        auto *s2 = new QTcpSocket;
        s2->setProxy(QNetworkProxy::NoProxy);
        s2->connectToHost(QHostAddress::LocalHost, board.port());
        DeviceLink::Guest again(*g.store, g.onion, host.code(), s2);
        QSignalSpy failed(&again, &DeviceLink::Guest::failed);
        QTRY_COMPARE(failed.count(), 1);
        QVERIFY(g.store->personKey() != a.store->personKey());
        QVERIFY(!a.store->isMyDevice(f.onion) && !a.store->isMyDevice(g.onion));
    }

    // Administrateur : nos autres postes le deviennent aussi, une fois (un retrait ensuite est respecté)
    void myDevicesBecomeAdmins()
    {
        Peer &a = peer('a'), &b = peer('b'), &e = peer('e');
        e.store->setPersonSeed(a.store->personSeed(), a.store->personSince());
        a.node->createGroup();
        a.node->setOnline(a.onion);
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        e.node->join(invitation(a));
        e.node->setOnline(e.onion);
        QTRY_VERIFY(linked(a, e) && linked(a, b) && linked(b, e));
        QTRY_VERIFY(a.node->isAdmin(e.onion));
        QTRY_VERIFY(b.node->isAdmin(e.onion)); // vu de tous
        QTRY_VERIFY(e.node->isAdmin());
        QVERIFY(!a.node->isAdmin(b.onion));

        // Rôle retiré à e : pas rendu à la reconnexion
        QVERIFY(a.node->setAdmin(e.onion, false));
        QTRY_VERIFY(!e.node->isAdmin());
        e.node->setOffline();
        e.node->setOnline(e.onion);
        QTRY_VERIFY(linked(a, e));
        QTest::qWait(300);
        QVERIFY(!a.node->isAdmin(e.onion));
        QVERIFY(!e.node->isAdmin());
    }

    // Poste délié (révocation signée) : plus un de nos postes, pour nous comme pour les autres membres ; lui-même
    // l'apprend et perd notre personne. Un certificat plus récent ne le rattache pas de nouveau (poste volé).
    void unlinkedDeviceIsNoLongerMine()
    {
        Peer &a = peer('a'), &b = peer('b'), &e = peer('e');
        const QByteArray personSeed = a.store->personSeed();
        e.store->setPersonSeed(personSeed, a.store->personSince());
        int unlinkedSignals = 0;
        connect(e.node.get(), &GroupNode::unlinked, this, [&] { ++unlinkedSignals; });
        a.node->createGroup();
        a.node->setOnline(a.onion);
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        e.node->join(invitation(a));
        e.node->setOnline(e.onion);
        QTRY_VERIFY(linked(a, e) && linked(a, b) && linked(b, e));
        QTRY_VERIFY(a.store->isMyDevice(e.onion) && e.store->isMyDevice(a.onion));
        QTRY_COMPARE(b.store->personOf(e.onion), a.store->personKey());

        // Révocation par une autre personne (b) : ignorée
        b.node->publishRevocation(Person::createRevocation(b.store->personSeed(), e.onion, 5));
        QTest::qWait(300);
        QVERIFY(a.store->isMyDevice(e.onion));
        QCOMPARE(e.store->personKey(), a.store->personKey());

        // a délie e : b l'apprend (directement, et par e qui la relaie), e aussi
        const QJsonObject revocation = Person::createRevocation(personSeed, e.onion, QDateTime::currentMSecsSinceEpoch());
        a.store->setRevocation(e.onion, revocation);
        a.node->publishRevocation(revocation);
        QVERIFY(!a.store->isMyDevice(e.onion));
        QTRY_VERIFY(b.store->personOf(e.onion).isEmpty());
        QTRY_VERIFY(e.store->personUnlinked());
        QVERIFY(e.store->personSeed().isEmpty());
        QCOMPARE(unlinkedSignals, 1);
        QVERIFY(!e.store->isMyDevice(a.onion));

        // Un poste volé garde la clé de personne : son certificat plus récent n'y change rien, sans alerte
        e.store->setPersonSeed(personSeed, QDateTime::currentMSecsSinceEpoch() + 1000);
        e.node->setOffline();
        e.node->setOnline(e.onion);
        QTRY_VERIFY(linked(a, e) && linked(b, e));
        QTest::qWait(300);
        QVERIFY(!a.store->isMyDevice(e.onion));
        QVERIFY(b.store->personOf(e.onion).isEmpty());
        QVERIFY(!b.system.join(";").contains("identité refusée"));
        QVERIFY(!a.system.join(";").contains("identité refusée"));

        // Un membre qui ne l'a pas encore vu l'apprend en se connectant (révocation envoyée avec les certificats)
        Peer &c = peer('c');
        c.node->join(invitation(a));
        c.node->setOnline(c.onion);
        QTRY_VERIFY(linked(a, c));
        QTRY_VERIFY(c.store->isUnlinked(e.onion));
        QVERIFY(c.store->personOf(e.onion).isEmpty());

        // Le poste volé crée un poste f à lui, avec la clé de personne gardée : ni b ni a ne le prennent pour
        // l'un des nôtres, même « parrainé » par e (délié)
        Peer &f = peer('f');
        f.store->setPersonSeed(personSeed, QDateTime::currentMSecsSinceEpoch());
        QJsonObject byE = Person::createCertificate(personSeed, f.store->identitySeed(), f.onion,
                                                    f.store->personSince());
        Person::vouch(byE, e.store->identitySeed(), e.onion);
        f.store->setOwnCertificate(byE);
        f.node->join(invitation(a));
        f.node->setOnline(f.onion);
        QTRY_VERIFY(linked(a, f) && linked(b, f));
        QTest::qWait(300);
        QVERIFY(b.store->personOf(f.onion).isEmpty());
        QVERIFY(!a.store->isMyDevice(f.onion));

        // Un vrai nouveau poste g, lié par a (qui le parraine) : reconnu, par b comme par a
        Peer &g = peer('g');
        g.store->setPersonSeed(personSeed, QDateTime::currentMSecsSinceEpoch());
        QJsonObject byA = Person::createCertificate(personSeed, g.store->identitySeed(), g.onion,
                                                    g.store->personSince());
        Person::vouch(byA, a.store->identitySeed(), a.onion);
        a.store->setCertificate(g.onion, byA);
        g.store->setOwnCertificate(byA);
        g.node->join(invitation(a));
        g.node->setOnline(g.onion);
        QTRY_COMPARE(b.store->personOf(g.onion), a.store->personKey());
        QVERIFY(a.store->isMyDevice(g.onion));
    }

private:
    // Synchronisation entre nos postes (cf. devicesync.h), sur le groupe de nos postes, sans fenêtre
    struct FakeHooks : DeviceSync::Hooks
    {
        QString onion;
        QStringList groups, wordList, left;
        QHash<QString, QString> names;
        QList<QPair<Invitation, QString>> joined;
        int nickChanges = 0, avatarChanges = 0;
        QStringList joinedGroups() const override { return groups; }
        QString localName(const QString &g) const override { return names.value(g); }
        std::optional<Invitation> invitationFor(const QString &g, const QString &, const QByteArray &) override
        {
            if (!groups.contains(g))
                return std::nullopt;
            return Invitation{Crypto::randomBytes(16), onion, "moi", QByteArray(32, 'k'), g};
        }
        bool joinConversation(const Invitation &inv, const QString &name) override
        {
            joined.append({inv, name});
            groups << inv.groupId;
            return true;
        }
        void leaveConversation(const QString &g) override
        {
            groups.removeAll(g);
            left << g;
        }
        QStringList words() const override { return wordList; }
        QHash<QString, QStringList> read; // lus, par conversation
        QHash<QString, QPair<QString, qint64>> modes; // mode de notification et date, par conversation
        QString notifyMode(const QString &g, qint64 *ts) const override
        {
            *ts = modes.value(g).second;
            return modes.value(g).first;
        }
        void setNotifyMode(const QString &g, const QString &mode, qint64 ts) override { modes.insert(g, {mode, ts}); }
        QHash<QString, QPair<QString, qint64>> drafts; // brouillon et date, par conversation
        QString draft(const QString &g, qint64 *ts) const override
        {
            *ts = drafts.value(g).second;
            return drafts.value(g).first;
        }
        void setDraft(const QString &g, const QString &text, qint64 ts) override { drafts.insert(g, {text, ts}); }
        QStringList readMessages(const QString &g) const override { return read.value(g); }
        bool markReadElsewhere(const QString &g, const QStringList &ids) override
        {
            bool added = false;
            for (const QString &id : ids)
                if (!read[g].contains(id)) {
                    read[g] << id;
                    added = true;
                }
            return added;
        }
        void profileChanged(bool nickname, bool avatar, const QStringList &newWords) override
        {
            nickChanges += nickname ? 1 : 0;
            avatarChanges += avatar ? 1 : 0;
            wordList += newWords;
        }
    };

private slots:
    void myDevicesStayInSync()
    {
        Peer &a = peer('a'), &e = peer('e'), &b = peer('b');
        e.store->setPersonSeed(a.store->personSeed(), a.store->personSince());
        e.store->setNickname(a.nick, a.store->nicknameTime()); // comme après la liaison
        const QString g1 = QString(64, '1'), g2 = QString(64, '2');
        FakeHooks ha, he;
        ha.onion = a.onion;
        he.onion = e.onion;
        ha.groups = QStringList{g1};
        ha.names.insert(g1, "Famille");
        ha.wordList = QStringList{"Kyxar"};
        he.wordList = QStringList{"Tor"};
        DeviceSync::Engine ea(*a.store, *a.node, ha), ee(*e.store, *e.node, he);

        // Le groupe de nos postes : à la connexion, chacun envoie son état
        a.node->createGroup();
        a.node->setOnline(a.onion);
        e.node->join(invitation(a));
        e.node->setOnline(e.onion);
        QTRY_VERIFY(linked(a, e));
        QTRY_COMPARE(he.joined.size(), 1); // rejointe sur e, avec son nom, par le code de a
        QCOMPARE(he.joined.first().first.groupId, g1);
        QCOMPARE(he.joined.first().first.onion, a.onion);
        QCOMPARE(he.joined.first().second, QString("Famille"));
        QTRY_VERIFY(he.wordList.contains("Kyxar")); // dictionnaires réunis
        QTRY_VERIFY(ha.wordList.contains("Tor"));
        QCOMPARE(ha.joined.size(), 0);

        // Messages lus : réunis, pour les conversations communes seulement
        ha.read.insert(g1, {"m1", "m2"});
        he.read.insert(g1, {"m3"});
        he.read.insert(g2, {"m9"}); // pas une conversation de a
        ea.publish();
        QTRY_COMPARE(he.read.value(g1), QStringList({"m3", "m1", "m2"}));
        ee.publish();
        QTRY_COMPARE(ha.read.value(g1), QStringList({"m1", "m2", "m3"}));
        QVERIFY(!ha.read.contains(g2));

        // Mode de notification : le choix le plus récent l'emporte ; valeur inconnue refusée
        ha.modes.insert(g1, {"forMe", 1000});
        he.modes.insert(g1, {"silent", 2000});
        ea.publish();
        ee.publish();
        QTRY_COMPARE(ha.modes.value(g1), qMakePair(QString("silent"), qint64(2000)));
        QCOMPARE(he.modes.value(g1), qMakePair(QString("silent"), qint64(2000)));
        ha.modes.insert(g1, {"", 3000}); // revenu au réglage général
        ea.publish();
        QTRY_COMPARE(he.modes.value(g1), qMakePair(QString(), qint64(3000)));
        he.modes.insert(g1, {"bruyant", 4000});
        ee.publish();
        QTest::qWait(200);
        QCOMPARE(ha.modes.value(g1), qMakePair(QString(), qint64(3000)));

        // Brouillon : le plus récent l'emporte, vidé compris (message envoyé)
        ha.drafts.insert(g1, {"Commencé ici", 1000});
        he.drafts.insert(g1, {"Continué là", 2000});
        ea.publish();
        ee.publish();
        QTRY_COMPARE(ha.drafts.value(g1), qMakePair(QString("Continué là"), qint64(2000)));
        QCOMPARE(he.drafts.value(g1).first, QString("Continué là"));
        ha.drafts.insert(g1, {QString(), 3000});
        ea.publish();
        QTRY_COMPARE(he.drafts.value(g1), qMakePair(QString(), qint64(3000)));
        he.drafts.insert(g1, {QString(5000, 'x'), 4000});
        ee.publish();
        QTRY_COMPARE(ha.drafts.value(g1).first.size(), DeviceSync::MaxDraftLength); // tronqué

        // Pseudo et avatar : le plus récent l'emporte
        const qint64 later = QDateTime::currentMSecsSinceEpoch() + 1000;
        e.store->setNickname("Nouveau pseudo", later);
        QImage blue(16, 16, QImage::Format_RGB32);
        blue.fill(Qt::blue);
        e.store->setOwnAvatar(Avatar::fromImage(blue), later);
        ee.publish();
        QTRY_COMPARE(a.store->nickname(), QString("Nouveau pseudo"));
        QTRY_COMPARE(a.store->ownAvatar(), e.store->ownAvatar());
        QCOMPARE(ha.nickChanges, 1);
        QCOMPARE(ha.avatarChanges, 1);
        a.store->setNickname("Plus ancien", later - 5000); // n'écrase pas le plus récent chez e
        ea.publish();
        QTest::qWait(200);
        QCOMPARE(e.store->nickname(), QString("Nouveau pseudo"));

        // Texte masqué dans les notifications : le choix le plus récent l'emporte, dans les deux sens
        QVERIFY(!a.store->hideNotificationText());
        e.store->setHideNotificationText(true, later);
        ee.publish();
        QTRY_VERIFY(a.store->hideNotificationText());
        QCOMPARE(a.store->hideNotificationTextTime(), later);
        a.store->setHideNotificationText(false, later - 5000); // plus ancien : sans effet chez e
        ea.publish();
        QTest::qWait(200);
        QVERIFY(e.store->hideNotificationText());
        a.store->setHideNotificationText(false, later + 1000);
        ea.publish();
        QTRY_VERIFY(!e.store->hideNotificationText());

        // Quittée sur e : quittée sur a ; rejointe de nouveau sur a : rejointe sur e
        QTest::qWait(5); // la décision suivante est strictement plus récente
        he.groups.removeAll(g1);
        ee.noteLeft(g1);
        QTRY_COMPARE(ha.left, QStringList({g1}));
        QVERIFY(!ha.groups.contains(g1));
        QTest::qWait(5);
        ha.groups << g1;
        ea.checkJoined();
        QTRY_COMPARE(he.joined.size(), 2);

        // Un de nos postes à l'horloge déréglée (date à deux jours) n'impose pas son choix pour toujours
        e.node->sendTo(a.onion, {{"t", "self-state"},
                                 {"n", "Du futur"},
                                 {"nt", double(QDateTime::currentMSecsSinceEpoch() + 2 * 24 * 3600 * 1000LL)},
                                 {"hn", true},
                                 {"hnt", 1e300}});
        QTest::qWait(300);
        QCOMPARE(a.store->nickname(), QString("Nouveau pseudo"));
        QVERIFY(!a.store->hideNotificationText());

        // Quelqu'un d'autre (b, admis dans le groupe de nos postes) ne peut rien nous imposer
        b.node->join(invitation(a));
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        b.node->sendTo(a.onion, {{"t", "self-state"},
                                 {"n", "Intrus"},
                                 {"nt", double(later + 100000)},
                                 {"hn", true},
                                 {"hnt", double(later + 100000)},
                                 {"c", QJsonArray{QJsonObject{{"g", g2}, {"in", false}, {"ts", double(later + 100000)}}}}});
        QTest::qWait(300);
        QCOMPARE(a.store->nickname(), QString("Nouveau pseudo"));
        QVERIFY(!a.store->hideNotificationText());
        QVERIFY(!ha.left.contains(g2));
    }

    void directInvitation()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        QObject guard;
        QList<Invitation> got;
        QStringList names, senders;
        connect(b.node.get(), &GroupNode::directInvitation, &guard,
                [&](const QString &from, const QString &, const Invitation &inv, const QString &name) {
                    senders << from;
                    got << inv;
                    names << name;
                });
        // A invite B à une autre conversation, par leur connexion
        const Invitation other{Crypto::randomBytes(16), a.onion, a.nick, a.store->identityKey(), QString(64, 'e')};
        QVERIFY(a.node->canInviteDirectly(b.onion));
        QVERIFY(a.node->inviteDirectly(b.onion, other, "Entre nous"));
        QTRY_COMPARE(got.size(), 1);
        QCOMPARE(senders.first(), a.onion);
        QCOMPARE(got.first().secret, other.secret);
        QCOMPARE(got.first().groupId, other.groupId);
        QCOMPARE(names.first(), QString("Entre nous"));

        // Personne ne transmet l'invitation d'un autre, ni ne se fait passer pour lui
        QVERIFY(!c.node->inviteDirectly(b.onion, other, {}));
        c.node->sendTo(b.onion, {{"t", "conv-invite"}, {"c", other.toCode()}});
        const Invitation stolenKey{Crypto::randomBytes(16), c.onion, c.nick, a.store->identityKey(), {}};
        c.node->sendTo(b.onion, {{"t", "conv-invite"}, {"c", stolenKey.toCode()}});
        // Ni le code de la conversation où l'on est déjà
        a.node->sendTo(b.onion, {{"t", "conv-invite"}, {"c", invitation(a).toCode()}});
        QTest::qWait(200);
        QCOMPARE(got.size(), 1);
    }

    void conversationsShareOneListener()
    {
        // P et Q partagent deux conversations, X et Y ; R n'est que dans Y. Une seule écoute par personne.
        struct Person
        {
            QString onion, nick;
            std::unique_ptr<QSettings> settings;
            std::unique_ptr<Switchboard> board;
            std::map<char, std::unique_ptr<GroupStore>> stores;
            std::map<char, std::unique_ptr<GroupNode>> nodes;
            std::map<char, QStringList> texts; // messages affichés, par conversation
        };
        std::map<char, Person> people;
        auto person = [&](char name) -> Person & {
            Person &p = people[name];
            if (p.board)
                return p;
            p.onion = QString(56, QLatin1Char(name)) + ".onion";
            p.nick = QStringLiteral("Personne %1").arg(name);
            p.settings = std::make_unique<QSettings>(m_dir->filePath(QStringLiteral("p%1.ini").arg(name)),
                                                     QSettings::IniFormat);
            GroupStore(*p.settings).ensureIdentity();
            GroupStore(*p.settings).setNickname(p.nick);
            p.board = std::make_unique<Switchboard>();
            [&] { QVERIFY(p.board->listen()); }();
            return p;
        };
        auto node = [&](char who, char conv) -> GroupNode & {
            Person &p = person(who);
            auto &n = p.nodes[conv];
            if (n)
                return *n;
            const QString id = QString(16, QLatin1Char(conv == 'x' ? '1' : '2'));
            p.stores[conv] = std::make_unique<GroupStore>(*p.settings, id);
            n = std::make_unique<GroupNode>(*p.stores[conv],
                                            m_dir->filePath(QStringLiteral("p%1-%2.jsonl").arg(who).arg(conv)),
                                            fastTiming());
            n->setFilesDir(m_dir->filePath(QStringLiteral("p%1-%2-fichiers").arg(who).arg(conv)));
            n->setDialer([&people](const QString &onion) {
                auto *s = new QTcpSocket;
                s->setProxy(QNetworkProxy::NoProxy);
                quint16 port = 1;
                for (auto &[name, other] : people)
                    if (other.onion == onion)
                        port = other.board->port();
                s->connectToHost(QHostAddress::LocalHost, port);
                return s;
            });
            QStringList *texts = &p.texts[conv];
            connect(n.get(), &GroupNode::messageAdded, this,
                    [texts](const QJsonObject &m, bool, GroupNode::Trust) { *texts << m.value("x").toString(); });
            p.board->add(n.get());
            return *n;
        };
        auto inv = [&](char who, char conv) -> Invitation {
            Person &p = person(who);
            return {p.stores[conv]->secret(), p.onion, p.nick, p.stores[conv]->identityKey(), node(who, conv).groupId()};
        };

        Person &pp = person('p'), &q = person('q'), &r = person('r');
        for (char conv : {'x', 'y'}) {
            node('p', conv).createGroup();
            node('p', conv).setOnline(pp.onion);
        }
        QCOMPARE(node('q', 'x').join(inv('p', 'x')), GroupNode::JoinResult::Joined);
        QCOMPARE(node('q', 'y').join(inv('p', 'y')), GroupNode::JoinResult::Joined);
        QCOMPARE(node('r', 'y').join(inv('p', 'y')), GroupNode::JoinResult::Joined);
        for (char conv : {'x', 'y'})
            node('q', conv).setOnline(q.onion);
        node('r', 'y').setOnline(r.onion);
        // Chaque conversation a ses propres connexions, toutes arrivées par la même écoute
        QTRY_VERIFY(node('p', 'x').isConnected(q.onion) && node('q', 'x').isConnected(pp.onion));
        QTRY_VERIFY(node('p', 'y').isConnected(q.onion) && node('q', 'y').isConnected(pp.onion));
        QTRY_VERIFY(node('p', 'y').isConnected(r.onion) && node('r', 'y').isConnected(pp.onion));
        QTRY_VERIFY(node('q', 'y').isConnected(r.onion)); // découverte par la liste des membres de P
        QVERIFY(!node('p', 'x').isConnected(r.onion));
        QVERIFY(!pp.stores['x']->isMember(r.onion));
        QVERIFY(node('p', 'x').groupId() != node('p', 'y').groupId());

        node('q', 'x').sendMessage("dans X");
        node('r', 'y').sendMessage("dans Y");
        QTRY_VERIFY(pp.texts['x'].contains("dans X"));
        QTRY_VERIFY(pp.texts['y'].contains("dans Y"));
        QTRY_VERIFY(q.texts['y'].contains("dans Y"));
        QTest::qWait(100);
        QVERIFY(!pp.texts['y'].contains("dans X") && !q.texts['x'].contains("dans Y"));
        QVERIFY(!r.texts['y'].contains("dans X"));

        // Quitter X ne touche pas à Y
        node('q', 'x').leaveGroup();
        QTRY_VERIFY(!node('p', 'x').isConnected(q.onion));
        QVERIFY(node('p', 'y').isConnected(q.onion));
        node('p', 'y').sendMessage("toujours là");
        QTRY_VERIFY(q.texts['y'].contains("toujours là"));

        // Les nœuds d'abord (les connexions adoptées sont à eux), puis les écoutes
        for (auto &[name, p] : people)
            p.nodes.clear();
    }

    // N'importe qui connaissant l'adresse peut ouvrir des connexions sans rien dire : elles ne ferment pas la
    // porte aux membres (la plus ancienne cède sa place), et finissent fermées
    void silentConnectionsDoNotLockTheDoor()
    {
        Peer &a = peer('a'), &b = peer('b');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        std::vector<std::unique_ptr<QTcpSocket>> silent;
        int connected = 0; // une fois chacune : les plus anciennes sont fermées pendant que les autres arrivent
        for (int i = 0; i < 2 * Switchboard::MaxPending; ++i) {
            silent.push_back(std::make_unique<QTcpSocket>());
            silent.back()->setProxy(QNetworkProxy::NoProxy);
            connect(silent.back().get(), &QTcpSocket::connected, this, [&connected] { ++connected; });
            silent.back()->connectToHost(QHostAddress::LocalHost, a.node->port());
        }
        QTRY_COMPARE(connected, 2 * Switchboard::MaxPending);
        QTest::qWait(100); // toutes acceptées par l'écoute de A
        QCOMPARE(b.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        b.node->setOnline(b.onion);
        QVERIFY2(QTest::qWaitFor([&] { return linked(a, b); }), whyNotLinked(a, b).constData());
        QTRY_COMPARE(silent.front()->state(), QAbstractSocket::UnconnectedState); // a cédé sa place

        // Muette trop longtemps : fermée, sans attendre d'être poussée dehors
        Switchboard board;
        board.setPendingTimeout(200);
        board.add(a.node.get());
        QVERIFY(board.listen());
        QTcpSocket mute;
        mute.setProxy(QNetworkProxy::NoProxy);
        mute.connectToHost(QHostAddress::LocalHost, board.port());
        QTRY_COMPARE(board.pendingCount(), 1);
        QTRY_COMPARE(mute.state(), QAbstractSocket::UnconnectedState);
        QCOMPARE(board.pendingCount(), 0);
    }

    // Un inventaire vide répété ne fait pas renvoyer tout l'historique à chaque fois : seulement une fois, puis à
    // nouveau à l'inventaire de contrôle suivant (un message perdu repart)
    void repeatedInventoryIsNotAmplified()
    {
        m_timing.syncIntervalMs = 4000; // renvoi possible après 2 s
        mesh();
        Peer &a = peer('a');
        for (const char *text : {"un", "deux", "trois"})
            QVERIFY(!a.node->sendMessage(text).isEmpty());

        // Un membre (connexion brute) qui réclame tout, trois fois de suite
        const QString xOnion = QString(56, QLatin1Char('x')) + ".onion";
        auto *s = new QTcpSocket;
        s->setProxy(QNetworkProxy::NoProxy);
        s->connectToHost(QHostAddress::LocalHost, a.node->port());
        PeerConnection x(s, true, a.store->secret(), "X", xOnion, Ed25519::generateSeed());
        int synced = 0;
        connect(&x, &PeerConnection::received, this, [&synced](const QJsonObject &o) {
            if (o.value("t").toString() == "sync")
                synced += int(o.value("m").toArray().size());
        });
        QTRY_VERIFY(x.isReady() && a.node->isConnected(xOnion));
        const QJsonObject everything{{"t", "inv"}, {"ids", QJsonArray()}};
        for (int i = 0; i < 3; ++i)
            x.send(everything);
        QTRY_COMPARE(synced, 3);
        QTest::qWait(200);
        QCOMPARE(synced, 3);

        QTest::qWait(2100);
        x.send(everything);
        QTRY_COMPARE(synced, 6);
    }

    // Deux inventaires à partir de la version 20 (cf. History::SplitVersion) : « inv » pour les messages,
    // « inv-game » pour les enregistrements des apps ; avec une version 19, l'inventaire unique d'avant
    void appRecordsHaveTheirOwnInventory()
    {
        mesh();
        Peer &a = peer('a');
        const QString message = Protocol::Message::id(a.node->sendMessage("un message"));
        const QString record = Protocol::Message::id(a.node->sendGameRecord("haze", "2026-12-01", "result", "1;0"));
        QVERIFY(!message.isEmpty() && !record.isEmpty());

        for (const int version : {Protocol::Version, History::SplitVersion - 1}) {
            const bool split = version >= History::SplitVersion;
            const QString xOnion = QString(56, split ? QLatin1Char('x') : QLatin1Char('y')) + ".onion";
            auto *s = new QTcpSocket;
            s->setProxy(QNetworkProxy::NoProxy);
            s->connectToHost(QHostAddress::LocalHost, a.node->port());
            PeerConnection x(s, true, a.store->secret(), "X", xOnion, Ed25519::generateSeed());
            x.setAdvertisedVersion(version);
            QHash<QString, QStringList> inventories; // type -> identifiants annoncés par A
            QStringList synced;
            connect(&x, &PeerConnection::received, this, [&](const QJsonObject &o) {
                const QString t = o.value("t").toString();
                if (t.startsWith("inv"))
                    for (const QJsonValue &id : o.value("ids").toArray())
                        inventories[t] << id.toString();
                if (t == "sync")
                    for (const QJsonValue &m : o.value("m").toArray())
                        synced << Protocol::Message::id(m.toObject());
            });
            QTRY_VERIFY(x.isReady() && a.node->isConnected(xOnion));
            QTRY_VERIFY(inventories.contains("inv"));
            QTest::qWait(100);
            if (split) {
                QVERIFY(inventories.value("inv").contains(message));
                QVERIFY(!inventories.value("inv").contains(record));
                QCOMPARE(inventories.value("inv-game"), QStringList{record});
            } else {
                QVERIFY(inventories.value("inv").contains(message));
                QVERIFY(inventories.value("inv").contains(record));
                QVERIFY(!inventories.contains("inv-game"));
            }

            // Ce que X n'a pas : seulement la partie de l'inventaire reçu
            x.send({{"t", "inv"}, {"ids", QJsonArray()}});
            QTRY_VERIFY(synced.contains(message));
            QTest::qWait(150);
            QCOMPARE(synced.contains(record), !split);
            if (split) {
                x.send({{"t", "inv-game"}, {"ids", QJsonArray()}});
                QTRY_VERIFY(synced.contains(record));
                QTest::qWait(150);
                QCOMPARE(synced.count(message), 1); // pas renvoyé
            }
        }
    }

    // Un inventaire de chaque sorte par demi-intervalle et par connexion : les suivants sont ignorés (chacun coûte un
    // parcours de l'historique) ; une autre sorte, ou une autre connexion, ont le leur
    void inventoriesAreRateLimited()
    {
        mesh();
        Peer &a = peer('a');
        const QString message = Protocol::Message::id(a.node->sendMessage("un message"));
        const QString record = Protocol::Message::id(a.node->sendGameRecord("haze", "2026-12-01", "result", "1;0"));
        QVERIFY(!message.isEmpty() && !record.isEmpty());
        const QString xOnion = QString(56, 'x') + ".onion";
        auto *s = new QTcpSocket;
        s->setProxy(QNetworkProxy::NoProxy);
        s->connectToHost(QHostAddress::LocalHost, a.node->port());
        PeerConnection x(s, true, a.store->secret(), "X", xOnion, Ed25519::generateSeed());
        QStringList synced;
        connect(&x, &PeerConnection::received, this, [&](const QJsonObject &o) {
            if (o.value("t").toString() == "sync")
                for (const QJsonValue &m : o.value("m").toArray())
                    synced << Protocol::Message::id(m.toObject());
        });
        QTRY_VERIFY(x.isReady() && a.node->isConnected(xOnion));
        x.send({{"t", "inv"}, {"ids", QJsonArray{message}}}); // X a tout : rien à envoyer
        QTest::qWait(150);
        QVERIFY(synced.isEmpty());
        x.send({{"t", "inv"}, {"ids", QJsonArray()}}); // aussitôt après : ignoré
        QTest::qWait(150);
        QVERIFY(synced.isEmpty());
        x.send({{"t", "inv-game"}, {"ids", QJsonArray()}}); // l'autre sorte : répondu
        QTRY_COMPARE(synced, QStringList{record});
    }

    // Un enregistrement de jeu reçu en direct, antérieur à ce qu'on synchronise (historique vidé), est refusé, comme
    // il le serait par « sync »
    void liveGameRecordsRespectTheSyncCutoff()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b'), &c = peer('c');
        a.node->clearHistory();
        const qint64 before = QDateTime::currentMSecsSinceEpoch() - 3600 * 1000;
        const QString old = Protocol::Message::id(b.node->sendGameRecord("haze", "r1", "result", "1;0", before));
        const QString fresh = Protocol::Message::id(b.node->sendGameRecord("haze", "r2", "result", "1;0"));
        QVERIFY(!old.isEmpty() && !fresh.isEmpty());
        QTRY_COMPARE(c.node->gameRecords("haze").size(), 2); // C n'a rien vidé
        QTRY_COMPARE(a.node->gameRecords("haze").size(), 1);
        QTest::qWait(150); // relais de C compris
        QCOMPARE(a.node->gameRecords("haze").size(), 1);
        QCOMPARE(Protocol::Message::id(a.node->gameRecords("haze").first()), fresh);
    }

    // Chaque enregistrement fait rejouer tout le jeu : un membre n'en impose pas plus de Apps::MaxRecentPerAuthor par
    // jeu sur la fenêtre de synchronisation (les siens restent sans borne chez lui, les autres jeux ne sont pas touchés)
    void gameRecordsPerAuthorAreBounded()
    {
        mesh();
        Peer &a = peer('a'), &b = peer('b');
        QTRY_COMPARE(b.node->groupId(), a.node->groupId());
        const int extra = 3;
        for (int i = 0; i < Apps::MaxRecentPerAuthor + extra; ++i)
            QVERIFY(!b.node->sendGameRecord("flood", "r", "move", QString::number(i)).isEmpty());
        QCOMPARE(b.node->gameRecords("flood").size(), Apps::MaxRecentPerAuthor + extra);
        QTRY_COMPARE_WITH_TIMEOUT(a.node->gameRecords("flood").size(), Apps::MaxRecentPerAuthor, 60000);
        QVERIFY(!b.node->sendGameRecord("autre", "r", "move", "1").isEmpty());
        QTRY_COMPARE(a.node->gameRecords("autre").size(), 1);
        QVERIFY(!a.node->sendGameRecord("flood", "r", "move", "a").isEmpty());
        QTRY_COMPARE(b.node->gameRecords("flood").size(), Apps::MaxRecentPerAuthor + extra + 1);
        QCOMPARE(a.node->gameRecords("flood").size(), Apps::MaxRecentPerAuthor + 1);
    }

    void cannotSendWithoutNetworkOrGroup()
    {
        Peer &a = peer('a');
        QVERIFY(a.node->sendMessage("x").isEmpty()); // pas de groupe
        a.node->createGroup();
        QVERIFY(a.node->sendMessage("x").isEmpty()); // pas de réseau, pas de membres
        a.node->setOnline(a.onion);
        QVERIFY(a.node->sendMessage("x").isEmpty()); // personne d'autre dans le groupe
        QCOMPARE(a.node->join(invitation(a)), GroupNode::JoinResult::OwnCode);
    }
};

QTEST_GUILESS_MAIN(TestGroupNode)
#include "tst_groupnode.moc"
