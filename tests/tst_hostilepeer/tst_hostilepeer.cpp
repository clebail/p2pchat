#include "../groupharness.h"

#include "edits.h"
#include "gamerecord.h"
#include "governance.h"
#include "history.h"
#include "protocol.h"
#include "reactions.h"

#include <QBuffer>
#include <QImage>
#include <QJsonArray>

// Pentest : un membre authentique mais hostile (M) envoie des trames fabriquées à de vrais nœuds, en local et sans
// Tor. Chaque test énonce la propriété qui doit tenir malgré l'attaque.
class TestHostilePeer : public GroupHarness
{
    Q_OBJECT

    static qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

    // Message signé par p, à l'identifiant choisi, lié à la conversation group
    static QJsonObject signedMessage(Peer &p, const QString &id, const QString &text, const QString &group)
    {
        QJsonObject m = Protocol::Message::create(p.store->identitySeed(), p.onion, p.nick, text, nowMs());
        m.insert("id", id);
        m.insert("s", Protocol::toB64(Ed25519::sign(p.store->identitySeed(), Protocol::Message::signingBytes(m))));
        Protocol::Message::bindToGroup(m, p.store->identitySeed(), group);
        return m;
    }

    // Adresse bien formée de personne, différente pour chaque i
    static QString fakeOnion(int i)
    {
        QString s(56, QLatin1Char('z'));
        for (int k = 0; k < 6; ++k, i /= 26)
            s[k] = QChar('a' + i % 26);
        return s + ".onion";
    }

    // Vrai quand to a traité tout ce que from lui a envoyé : message direct seulement (diffusé, il arriverait plus vite
    // par le relais d'un autre membre)
    static bool drained(Peer &from, Peer &to)
    {
        const QJsonObject last =
            signedMessage(from, QString::fromLatin1(Crypto::randomBytes(12).toHex()), "fin", from.node->groupId());
        from.node->sendTo(to.onion, last);
        return QTest::qWaitFor([&] { return countId(to.added, Protocol::Message::id(last)) == 1; }, 120000);
    }

    static void sync(Peer &from, Peer &to, const QJsonObject &record)
    {
        from.node->sendTo(to.onion, {{"t", "sync"}, {"m", QJsonArray{record}}});
    }

private slots:
    void initTestCase() { startTraces(); }
    void cleanupTestCase() { stopTraces(); }
    void initTestCase_data() { addModes(); }
    void init() { setUp(); }
    void cleanup() { tearDown(); }

    void forgedAuthorIsRefused()
    {
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        const QString id(24, 'b');
        QJsonObject forged = signedMessage(m, id, "faux", m.node->groupId());
        forged.insert("a", a.onion);
        m.node->sendTo(c.onion, forged);
        sync(m, c, forged);
        QVERIFY(drained(m, c));
        QCOMPARE(countId(c.added, id), 0);
    }

    void memberCannotSetSecretOrName()
    {
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        const QByteArray before = c.store->secret();
        m.node->sendTo(c.onion, {{"t", "gov-secret"}, {"seq", 0}, {"k", Protocol::toB64(Crypto::randomBytes(16))}});
        QJsonObject name = Governance::createName(m.store->identitySeed(), m.onion, m.node->groupId(), "pirate", nowMs());
        m.node->sendTo(c.onion, name);
        name.insert("a", a.onion); // au nom de l'administrateur
        m.node->sendTo(c.onion, name);
        QVERIFY(drained(m, c));
        QCOMPARE(c.store->secret(), before);
        QVERIFY(c.node->sharedName().isEmpty());
    }

    void malformedFramesAreSurvived()
    {
        // Chaque type de trame, avec chaque champ d'un mauvais type ou d'une valeur absurde
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        const QList<QJsonValue> junk{QJsonValue(), true, -1, 1e308, -1e308, 4294967296.0, "", "x",
                                     QString(1000, QChar(0xD800)), QJsonArray{},
                                     QJsonArray{QJsonArray{}, 1, QJsonValue()}, QJsonObject{{"a", QJsonObject{}}}};
        const QStringList types{"members", "presence", "inv", "inv-game", "sync", "react", "edit", "game", "gov",
                                "gov-secret", "gov-leave", "conv-name", "devices", "conv-avatar", "avatar-have", "avatar",
                                "conv-invite", "typing", "file-have", "file-want", "file-chunk", "file-none", "msg",
                                "term-x", "pw-x", "self-x", "hello", ""};
        const QStringList fields{"m", "on", "ids", "records", "keys", "seq", "k", "a", "ts", "s", "c", "r",
                                 "h", "n", "files", "f", "i", "d", "id", "x", "sg", "img", "o"};
        for (const QString &type : types)
            for (const QJsonValue &j : junk) {
                QJsonObject all{{"t", type}};
                for (const QString &f : fields) {
                    m.node->sendTo(c.onion, {{"t", type}, {f, j}});
                    all.insert(f, j);
                }
                m.node->sendTo(c.onion, all);
            }
        QVERIFY(drained(m, c)); // tout est lu, et la connexion tient
        QVERIFY(linked(m, c));
    }

    void refusedGovernancePinsNoKey()
    {
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        const int count = 300;
        QJsonArray records;
        QJsonObject keys;
        for (int i = 0; i < count; ++i) {
            const QByteArray seed = Ed25519::generateSeed();
            // Bien formés et bien signés, mais pas à la suite de la chaîne
            records = QJsonArray{Governance::create(seed, fakeOnion(i), nullptr, {}, {}, "secret", nowMs())};
            keys = QJsonObject{{fakeOnion(i), Protocol::toB64(Ed25519::publicKey(seed))}};
            m.node->sendTo(c.onion, {{"t", "gov"}, {"records", records}, {"keys", keys}});
        }
        // Et en une trame, sans même un enregistrement lisible
        for (int i = 0; i < count; ++i) {
            records.append(QJsonObject{{"a", fakeOnion(i)}});
            keys.insert(fakeOnion(i), Protocol::toB64(Crypto::randomBytes(32)));
        }
        m.node->sendTo(c.onion, {{"t", "gov"}, {"records", records}, {"keys", keys}});
        QVERIFY(drained(m, c));
        for (int i = 0; i < count; ++i)
            QVERIFY(c.store->pinnedKey(fakeOnion(i)).isEmpty());
    }

    void announcedNickIsCleaned()
    {
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        const QString nick = QString("Eve\n\nSystème : mise à jour ") + QChar(0x202E) + QChar(0x2066) + QString(5000, 'x');
        m.node->sendTo(c.onion, {{"t", "members"},
                                 {"m", QJsonArray{QJsonObject{{"o", fakeOnion(1)},
                                                              {"n", nick},
                                                              {"k", Protocol::toB64(Crypto::randomBytes(32))}}}}});
        QTRY_VERIFY(c.store->isMember(fakeOnion(1)));
        const QString shown = c.store->nickOf(fakeOnion(1));
        QCOMPARE(shown.size(), Protocol::MaxNickLength);
        for (const QChar bad : {QChar('\n'), QChar(0x202E), QChar(0x2066)})
            QVERIFY(!shown.contains(bad));
        QVERIFY(c.system.contains("membre " + shown)); // l'interface reçoit le même, pas le brut
    }

    void ownMessageFromAnotherConversationIsRefused()
    {
        // M, membre de deux conversations de C, lui rend dans l'une un message que C a écrit dans l'autre
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        const QString elsewhere(24, 'a'), stripped(24, 'b'), here(24, 'c');
        sync(m, c, signedMessage(c, elsewhere, "oui, d'accord", QString(64, 'f')));
        QJsonObject o = signedMessage(c, stripped, "oui, d'accord", QString(64, 'f'));
        o.remove("sg"); // lien retiré : la date signée dit qu'il devrait y être
        sync(m, c, o);
        sync(m, c, signedMessage(c, here, "perdu puis retrouvé", c.node->groupId()));
        QTRY_COMPARE(countId(c.added, here), 1); // les nôtres, d'ici, reviennent toujours
        QCOMPARE(countId(c.added, elsewhere), 0);
        QCOMPARE(countId(c.added, stripped), 0);
    }

    void replayedLeaveIsRefused()
    {
        // M rejoue un vrai départ de A, signé par lui : d'une autre conversation, ou d'ici mais ancien (A est revenu)
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        QTRY_COMPARE(m.node->groupId(), a.node->groupId());
        Peer &d = peer('d'); // arrivé ensuite : il n'a rien vu de l'ancien départ
        QCOMPARE(d.node->join(invitation(m)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTRY_VERIFY(linked(m, d) && linked(a, d));
        QTRY_COMPARE(d.node->groupId(), a.node->groupId());
        const QByteArray seed = a.store->identitySeed();
        const qint64 day = Protocol::Message::MaxClockSkewMs;
        const QJsonObject elsewhere = Governance::createLeave(seed, a.onion, QString(64, 'f'), nowMs());
        QJsonObject stripped = elsewhere; // présenté comme celui d'une version précédente
        stripped.remove("sg");
        const QJsonObject old = Governance::createLeave(seed, a.onion, a.node->groupId(), nowMs() - day - 60000);
        for (Peer *victim : {&c, &d}) {
            for (const QJsonObject &leave : {elsewhere, stripped, old})
                m.node->sendTo(victim->onion, leave);
            QVERIFY(drained(m, *victim));
            QVERIFY(!victim->system.contains("parti " + a.nick));
            QVERIFY(victim->store->isMember(a.onion));
        }
        // Le vrai, lui, compte toujours, même apporté par un autre
        m.node->sendTo(c.onion, Governance::createLeave(seed, a.onion, a.node->groupId(), nowMs()));
        QTRY_VERIFY(c.system.contains("parti " + a.nick));
    }

    void previousVersionCanStillLeave()
    {
        // A, en version 20, ne signe que l'ancienne forme : son départ est accepté tant qu'on ne l'a pas vu plus récent
        peer('a').node->setAdvertisedVersion(Governance::LeaveVersion - 1);
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        QVERIFY(!c.store->isLeaveBound(a.onion));
        QVERIFY(c.store->isLeaveBound(m.onion));
        QJsonObject leave = Governance::createLeave(a.store->identitySeed(), a.onion, {}, nowMs());
        QVERIFY(!leave.contains("sg"));
        a.node->sendTo(c.onion, leave);
        QTRY_VERIFY(c.system.contains("parti " + a.nick));
    }

    void relayCannotReplaceOrStripMessage()
    {
        // A écrit pendant l'absence de C. À son retour, C ne joint que M, qui lui envoie d'abord d'autres
        // enregistrements au même identifiant, puis le message amputé ou abîmé
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        m_cut.insert({a.onion, c.onion});
        m_cut.insert({m.onion, c.onion});
        c.node->closeAll();
        QTRY_VERIFY(!a.node->isConnected(c.onion) && !m.node->isConnected(c.onion));
        QImage red(8, 8, QImage::Format_RGB32);
        red.fill(Qt::red);
        QByteArray jpeg;
        QBuffer buffer(&jpeg);
        QVERIFY(buffer.open(QIODevice::WriteOnly) && red.save(&buffer, "JPG"));
        const QString quoted(24, 'c');
        const QJsonObject sent = a.node->sendMessage("le vrai", {quoted, jpeg, {}});
        const QString id = Protocol::Message::id(sent), group = a.node->groupId();
        QTRY_COMPARE(countId(m.added, id), 1);

        const QByteArray seed = m.store->identitySeed();
        QList<QJsonObject> attacks{signedMessage(m, id, "rien à signaler", group)};
        QJsonObject react = Reactions::create(seed, m.onion, quoted, Reactions::Allowed.first(), true, nowMs());
        react.insert("id", id);
        react.insert("s", Protocol::toB64(Ed25519::sign(seed, Reactions::signingBytes(react))));
        QJsonObject edit = Edits::create(seed, m.onion, quoted, "autre", false, nowMs());
        edit.insert("id", id);
        edit.insert("s", Protocol::toB64(Ed25519::sign(seed, Edits::signingBytes(edit))));
        QJsonObject game = Apps::create(seed, m.onion, "jeu", "r", "k", "x", nowMs());
        game.insert("id", id);
        game.insert("s", Protocol::toB64(Ed25519::sign(seed, Apps::signingBytes(game))));
        for (QJsonObject r : {react, edit, game}) {
            Protocol::Message::bindToGroup(r, seed, group);
            attacks << r;
        }
        for (const QStringList &removed : {QStringList{"img", "si"}, QStringList{"si"}, QStringList{"r", "sr"},
                                           QStringList{"sr"}, QStringList{"sg"}}) {
            QJsonObject stripped = sent;
            for (const QString &field : removed)
                stripped.remove(field);
            attacks << stripped;
        }
        QJsonObject damaged = sent;
        damaged.insert("si", sent.value("s"));
        attacks << damaged;

        QObject scope;
        connect(m.node.get(), &GroupNode::peerReady, &scope, [&](const QString &onion) {
            for (const QJsonObject &r : attacks) { // avant que M (son vrai nœud) ne réponde à l'inventaire de C
                if (onion != c.onion)
                    return;
                m.node->sendTo(c.onion, r);
                sync(m, c, r);
            }
        });
        m_cut.remove({m.onion, c.onion});
        c.node->reconnectNow();
        m.node->reconnectNow();
        QTRY_VERIFY(linked(m, c));
        QTRY_COMPARE(countId(c.added, id), 1);
        QVERIFY(drained(m, c));
        QCOMPARE(countId(c.added, id), 1);
        const auto got = std::find_if(c.added.cbegin(), c.added.cend(),
                                      [&](const QJsonObject &r) { return Protocol::Message::id(r) == id; });
        QCOMPARE(got->value("a").toString(), a.onion);
        QCOMPARE(c.node->verifiedImage(*got, false), jpeg);
        QCOMPARE(c.node->verifiedReplyTo(*got, false), quoted);
    }

    void forgedCopyDoesNotDelayMessage()
    {
        // Une copie à la signature fausse, arrivée la première, ne fait pas ignorer le vrai message
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        QJsonObject real = Protocol::Message::create(a.store->identitySeed(), a.onion, a.nick, "urgent", nowMs());
        Protocol::Message::bindToGroup(real, a.store->identitySeed(), a.node->groupId());
        QJsonObject fake = real;
        fake.insert("s", real.value("sg"));
        m.node->sendTo(c.onion, fake);
        m.node->sendTo(c.onion, real);
        QVERIFY(drained(m, c));
        QCOMPARE(countId(c.added, Protocol::Message::id(real)), 1);
        QCOMPARE(int(c.system.count("message falsifié " + a.nick)), 1);
    }

    void floodIsBounded_data()
    {
        QTest::addColumn<int>("records");
        QTest::addColumn<qint64>("bytes");
        QTest::addColumn<qint64>("age"); // date déclarée : récente, ou hors de la fenêtre de synchronisation
        QTest::newRow("nombre") << 20 << qint64(1 << 30) << qint64(0);
        QTest::newRow("nombre, vieille date") << 20 << qint64(1 << 30) << 2 * History::SyncWindowMs;
        QTest::newRow("volume") << 1000 << qint64(20 * 1024) << qint64(0);
    }

    void floodIsBounded()
    {
        QFETCH(int, records);
        QFETCH(qint64, bytes);
        QFETCH(qint64, age);
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        GroupNode::Limits limits;
        limits.records = records;
        limits.bytes = bytes;
        c.node->setLimits(limits);
        const QByteArray seed = m.store->identitySeed();
        const QString group = m.node->groupId();
        const auto send = [&](QJsonObject r, bool bySync) {
            Protocol::Message::bindToGroup(r, seed, group);
            if (bySync)
                sync(m, c, r);
            else
                m.node->sendTo(c.onion, r);
        };
        for (int i = 0; i < 60; ++i) {
            const qint64 ts = nowMs() - age;
            send(Protocol::Message::create(seed, m.onion, m.nick, QString(1000, 'x'), ts), i % 2);
            send(Reactions::create(seed, m.onion, QString::number(i), Reactions::Allowed.first(), true, ts), i % 2);
            send(Edits::create(seed, m.onion, QString::number(i), QString(1000, 'y'), false, ts), i % 2);
        }
        QTRY_VERIFY(c.system.contains("limite " + m.nick));
        // Les autres ne sont pas touchés
        a.node->sendTo(c.onion, signedMessage(a, QString(24, 'd'), "moi, je peux", group));
        QTRY_COMPARE(countId(c.added, QString(24, 'd')), 1);
        QTest::qWait(500);
        QCOMPARE(int(c.system.count("limite " + m.nick)), 1); // dit une fois
        QFile history(m_dir->filePath("c.jsonl"));
        QVERIFY(history.open(QIODevice::ReadOnly));
        const QByteArray kept = history.readAll();
        QVERIFY2(kept.count('\n') <= records + 1, qPrintable(QString::number(kept.count('\n'))));
        QVERIFY2(kept.size() < 2 * bytes + 4096, qPrintable(QString::number(kept.size()))); // chiffré : un tiers de plus
    }

    void limitsSurviveRestart()
    {
        // L'historique relu redonne le compte, sans y mettre les messages sortis de la fenêtre
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        const QString group = m.node->groupId();
        const auto send = [&](const QString &id, qint64 ts) {
            QJsonObject r = signedMessage(m, id, "x", group);
            r.insert("ts", double(ts));
            r.insert("s", Protocol::toB64(Ed25519::sign(m.store->identitySeed(), Protocol::Message::signingBytes(r))));
            m.node->sendTo(c.onion, r);
        };
        for (int i = 0; i < 5; ++i) {
            send(QStringLiteral("vieux%1").arg(i), nowMs() - 2 * History::SyncWindowMs);
            send(QStringLiteral("recent%1").arg(i), nowMs());
        }
        QTRY_COMPARE(c.added.size(), 10);
        c.node->closeAll();
        start(c, 'c');
        GroupNode::Limits limits;
        limits.records = 7; // 5 récents, donc encore 2
        c.node->setLimits(limits);
        c.node->loadHistory();
        c.node->setOnline(c.onion);
        QTRY_VERIFY(linked(m, c));
        for (int i = 0; i < 3; ++i)
            send(QStringLiteral("apres%1").arg(i), nowMs());
        QTRY_VERIFY(c.system.contains("limite " + m.nick));
        QCOMPARE(countId(c.added, "apres0"), 1);
        QCOMPARE(countId(c.added, "apres1"), 1);
        QCOMPARE(countId(c.added, "apres2"), 0);
    }

    void oversizedTextAndUnknownFieldsAreDropped()
    {
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), a.node->groupId());
        const QString group = a.node->groupId(), tooLong(24, 'a'), longest(24, 'b');
        m.node->sendTo(c.onion, signedMessage(m, tooLong, QString(Protocol::MaxTextLength + 1, 'x'), group));
        sync(m, c, signedMessage(m, tooLong, QString(Protocol::MaxTextLength + 1, 'x'), group));
        m.node->sendTo(c.onion, signedMessage(m, longest, QString(Protocol::MaxTextLength, 'x'), group));
        // M gonfle le message de A en le relayant
        QJsonObject real = Protocol::Message::create(a.store->identitySeed(), a.onion, a.nick, "court", nowMs());
        Protocol::Message::bindToGroup(real, a.store->identitySeed(), group);
        QJsonObject padded = real;
        padded.insert("zz", QString(200 * 1024, 'z'));
        m.node->sendTo(c.onion, padded);
        QVERIFY(drained(m, c));
        QCOMPARE(countId(c.added, tooLong), 0);
        QCOMPARE(countId(c.added, longest), 1);
        const QString id = Protocol::Message::id(real);
        QCOMPARE(countId(c.added, id), 1);
        for (const QJsonObject &r : c.added)
            QVERIFY(!r.contains("zz"));
        QVERIFY(m.node->sendMessage(QString(Protocol::MaxTextLength + 1, 'x')).isEmpty()); // ni envoyé
    }

    void automaticDownloadsAreBounded()
    {
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        GroupNode::Limits limits;
        limits.autoFiles = 25000;
        c.node->setLimits(limits);
        QStringList ids;
        for (int i = 0; i < 4; ++i) {
            const QString path = m_dir->filePath(QStringLiteral("f%1.bin").arg(i));
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray(10000, char('a' + i)));
            f.close();
            const QJsonObject sent = m.node->sendFile(path, {}, {});
            QVERIFY(!sent.isEmpty());
            ids << m.node->verifiedFile(sent, true)->id();
            QTRY_COMPARE(countId(c.added, Protocol::Message::id(sent)), 1);
        }
        QTRY_COMPARE(c.node->fileState(ids[1]).kind, GroupNode::FileState::Complete);
        QTRY_COMPARE(c.node->fileState(ids[0]).kind, GroupNode::FileState::Complete);
        QTest::qWait(300);
        QCOMPARE(c.node->fileState(ids[2]).kind, GroupNode::FileState::NotDownloaded);
        QCOMPARE(c.node->fileState(ids[3]).kind, GroupNode::FileState::NotDownloaded);
        c.node->download(ids[2]); // sur un clic : toujours possible
        QTRY_COMPARE(c.node->fileState(ids[2]).kind, GroupNode::FileState::Complete);
    }

    void gameLimitHoldsAcrossNames()
    {
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        const int games = 50, extra = 100;
        const auto total = [&] {
            qsizetype n = 0;
            for (int g = 0; g < games; ++g)
                n += c.node->gameRecords(QStringLiteral("jeu%1").arg(g)).size();
            return n;
        };
        for (int i = 0; i < Apps::MaxRecentAllGames + extra; ++i) {
            QJsonObject r = Apps::create(m.store->identitySeed(), m.onion, QStringLiteral("jeu%1").arg(i % games), "r", "k",
                                         "x", nowMs());
            Protocol::Message::bindToGroup(r, m.store->identitySeed(), m.node->groupId());
            m.node->sendTo(c.onion, r);
        }
        QVERIFY(drained(m, c));
        QCOMPARE(total(), qsizetype(Apps::MaxRecentAllGames));
    }
};

QTEST_MAIN(TestHostilePeer)
#include "tst_hostilepeer.moc"
