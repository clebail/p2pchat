#ifndef GROUPHARNESS_H
#define GROUPHARNESS_H

#include "crypto.h"
#include "groupnode.h"
#include "invitation.h"
#include "keystore.h"
#include "peerconnection.h"
#include "vault.h"

#include <QElapsedTimer>
#include <QNetworkProxy>
#include <QSettings>
#include <QTcpSocket>
#include <QTemporaryDir>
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
class GroupHarness : public QObject
{
protected:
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
        connect(p.node.get(), &GroupNode::sendingLimited, this,
                [pp](const QString &, const QString &nick) { pp->system << "limite " + nick; });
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

    // À appeler par les fonctions du même rôle de chaque test (initTestCase, init…)
    static void startTraces()
    {
        g_clock.start();
        g_previousHandler = qInstallMessageHandler(keepTraces);
    }

    static void stopTraces() { qInstallMessageHandler(g_previousHandler); }

    static void addModes()
    {
        QTest::addColumn<bool>("sealed");
        QTest::newRow("en clair") << false;
        QTest::newRow("coffre ouvert") << true;
    }

    void setUp()
    {
        m_timing = fastTiming();
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        if (sealed()) {
            m_vaultSettings = std::make_unique<QSettings>(m_dir->filePath("coffre.ini"), QSettings::IniFormat);
            QCOMPARE(Vault::open(*m_vaultSettings, &m_keyStore, {}, nullptr), Vault::Ready);
        }
    }

    void tearDown()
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
};

#endif // GROUPHARNESS_H
