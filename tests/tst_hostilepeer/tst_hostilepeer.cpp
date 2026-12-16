#include "../groupharness.h"

#include "edits.h"
#include "filestore.h"
#include "gamerecord.h"
#include "governance.h"
#include "history.h"
#include "person.h"
#include "protocol.h"
#include "reactions.h"

#include <QBuffer>
#include <QImage>
#include <QJsonArray>
#include <QTcpServer>
#include <QtEndian>

#include <atomic>
#include <thread>
#include <vector>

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

    struct Fake
    {
        QString onion;
        QByteArray seed;
    };
    // from présente à to des membres inventés, dont il a les clés
    static QList<Fake> introduce(Peer &from, Peer &to, int first, int count)
    {
        QList<Fake> fakes;
        QJsonArray list;
        for (int i = first; i < first + count; ++i) {
            const Fake f{fakeOnion(i), Ed25519::generateSeed()};
            fakes << f;
            list.append(QJsonObject{{"o", f.onion}, {"n", "faux"}, {"k", Protocol::toB64(Ed25519::publicKey(f.seed))}});
        }
        from.node->sendTo(to.onion, {{"t", "members"}, {"m", list}});
        return fakes;
    }
    static int pinnedFakes(Peer &p, int count)
    {
        int pinned = 0;
        for (int i = 0; i < count; ++i)
            pinned += p.store->pinnedKey(fakeOnion(i)).isEmpty() ? 0 : 1;
        return pinned;
    }

    QString randomFile(const QString &name, int size) const
    {
        QFile f(m_dir->filePath(name));
        return f.open(QIODevice::WriteOnly) && f.write(Crypto::randomBytes(size)) == size ? f.fileName() : QString();
    }
    static QString fileIdOf(Peer &p, const QString &message)
    {
        for (const QJsonObject &m : std::as_const(p.added))
            if (Protocol::Message::id(m) == message)
                if (const auto info = p.node->verifiedFile(m, false))
                    return info->id();
        return {};
    }

    static QByteArray frame(const QByteArray &payload)
    {
        QByteArray size(4, '\0');
        qToBigEndian<quint32>(quint32(payload.size()), size.data());
        return size + payload;
    }
    static QByteArray keyFrame(const QByteArray &key) { return frame("P2PCHAT1" + key); } // cf. PeerConnection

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

    // ---- Faux membres : M en invente autant qu'il veut, et signe à leur place

    void fakeMembersShareOneLimit()
    {
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        GroupNode::Limits limits;
        limits.records = 20;
        c.node->setLimits(limits);
        const QString group = m.node->groupId();
        const QList<Fake> fakes = introduce(m, c, 0, 20);
        for (const Fake &f : fakes)
            for (int i = 0; i < limits.records; ++i) {
                QJsonObject r = Protocol::Message::create(f.seed, f.onion, "faux", "x", nowMs());
                Protocol::Message::bindToGroup(r, f.seed, group);
                m.node->sendTo(c.onion, r);
            }
        QVERIFY(drained(m, c));
        const auto kept = std::count_if(c.added.cbegin(), c.added.cend(),
                                        [](const QJsonObject &r) { return r.value("n").toString() == "faux"; });
        QVERIFY2(kept <= limits.records, qPrintable(QStringLiteral("%1 messages gardés").arg(kept)));
        a.node->sendTo(c.onion, signedMessage(a, QString(24, 'd'), "moi, je peux", group)); // pas touché
        QTRY_COMPARE(countId(c.added, QString(24, 'd')), 1);
    }

    void fakeMembersCannotCycle()
    {
        // Présentés, partis, remplacés par d'autres : chacun laisse sa clé dans le trousseau
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        const int batches = 20, size = 20;
        for (int b = 0; b < batches; ++b)
            for (const Fake &f : introduce(m, c, b * size, size))
                m.node->sendTo(c.onion, Governance::createLeave(f.seed, f.onion, m.node->groupId(), nowMs()));
        QVERIFY(drained(m, c));
        const int pinned = pinnedFakes(c, batches * size);
        QVERIFY2(pinned <= 128, qPrintable(QStringLiteral("%1 clés retenues").arg(pinned)));
        QVERIFY(linked(m, c));
    }

    void impostorsCannotFillKeyring()
    {
        // M se connecte sous des adresses inventées (il a le secret), sans passer par la liste des membres
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        const int count = 200;
        for (int i = 0; i < count; ++i) {
            auto *s = new QTcpSocket;
            s->setProxy(QNetworkProxy::NoProxy);
            s->connectToHost(QHostAddress::LocalHost, c.node->port());
            PeerConnection p(s, true, m.store->secret(), "faux", fakeOnion(i), Ed25519::generateSeed());
            QSignalSpy closed(&p, &PeerConnection::closed);
            QSignalSpy ready(&p, &PeerConnection::ready);
            QTRY_VERIFY(ready.count() + closed.count() > 0);
            QTest::qWait(1);
        }
        QTest::qWait(200);
        const int pinned = pinnedFakes(c, count);
        QVERIFY2(pinned <= 128, qPrintable(QStringLiteral("%1 clés retenues").arg(pinned)));
        QVERIFY(linked(a, c)); // les vrais membres ne sont pas touchés
    }

    void callerIsConfirmedByCallback()
    {
        // B a appelé A : A l'appelle une fois à son tour, et sait alors que l'adresse est bien la sienne
        Peer &a = peer('a'), &b = peer('b');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        QCOMPARE(b.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
        QSignalSpy lostA(a.node.get(), &GroupNode::peerLost), readyA(a.node.get(), &GroupNode::peerReady);
        QStringList fromA, fromB; // écrits pendant la vérification
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 400) {
            fromA << Protocol::Message::id(a.node->sendMessage("de A"));
            fromB << Protocol::Message::id(b.node->sendMessage("de B"));
            QTest::qWait(10);
        }
        QTRY_VERIFY(a.store->isKeyConfirmed(b.onion));
        QTRY_VERIFY(linked(a, b));
        const auto missing = [&] {
            qsizetype n = 0;
            for (const QString &id : std::as_const(fromA))
                n += countId(b.added, id) != 1;
            for (const QString &id : std::as_const(fromB))
                n += countId(a.added, id) != 1;
            return n;
        };
        QTRY_COMPARE(missing(), qsizetype(0)); // les derniers sont peut-être encore en route
        QCOMPARE(lostA.count() + readyA.count(), 0); // la connexion en service n'a pas bougé
        QVERIFY(a.system.filter("hors ligne").isEmpty() && b.system.filter("hors ligne").isEmpty());

        // Un imposteur, qui a le secret mais pas l'adresse qu'il annonce, ne l'est jamais
        auto *s = new QTcpSocket;
        s->setProxy(QNetworkProxy::NoProxy);
        s->connectToHost(QHostAddress::LocalHost, a.node->port());
        PeerConnection p(s, true, b.store->secret(), "faux", fakeOnion(1), Ed25519::generateSeed());
        QTRY_VERIFY(a.node->isConnected(fakeOnion(1)));
        QTest::qWait(500);
        QVERIFY(!a.store->isKeyConfirmed(fakeOnion(1)));
    }

    void impostorIsUnmaskedByCallback()
    {
        // M se présente à A, le premier, sous l'adresse de D, qu'il ne tient pas : en la vérifiant, A tombe sur D
        Peer &a = peer('a'), &d = peer('d');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        d.store->setSecret(a.store->secret());
        d.node->setOnline(d.onion);
        auto *s = new QTcpSocket;
        s->setProxy(QNetworkProxy::NoProxy);
        s->connectToHost(QHostAddress::LocalHost, a.node->port());
        PeerConnection p(s, true, a.store->secret(), "faux D", d.onion, Ed25519::generateSeed());
        QSignalSpy closed(&p, &PeerConnection::closed);
        QTRY_VERIFY(a.store->isKeyConfirmed(d.onion));
        QCOMPARE(a.store->pinnedKey(d.onion), d.store->identityKey());
        QTRY_COMPARE(closed.count(), 1);
        QVERIFY(!a.system.filter("clé remplacée").isEmpty());
    }

    void newcomerEntersDespiteFakeMembers()
    {
        // La conversation est pleine de faux membres : un vrai invité entre quand même
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        introduce(m, c, 0, GroupStore::MaxMembers);
        introduce(m, a, 0, GroupStore::MaxMembers);
        QVERIFY(drained(m, c) && drained(m, a));
        QCOMPARE(c.store->members().size(), GroupStore::MaxMembers);
        Peer &d = peer('d');
        QCOMPARE(d.node->join(invitation(c)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTRY_VERIFY(linked(c, d));
        QTRY_VERIFY(c.store->isMember(d.onion));
    }

    // ---- Fichiers

    void falseSheetCannotBlockFile_data()
    {
        QTest::addColumn<int>("size");
        QTest::newRow("pris d'office") << 500 * 1024;
        QTest::newRow("pris sur un clic") << int(Files::AutoDownloadBytes) + 500 * 1024;
    }

    void falseSheetCannotBlockFile()
    {
        // M annonce le premier l'empreinte du fichier d'un autre, avec de faux morceaux et un autre nom
        QFETCH(int, size);
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        const QString path = randomFile("vacances.jpg", size);
        auto sheet = m.node->files().import(path);
        QVERIFY(sheet);
        const QString id = sheet->id();
        m.node->files().remove(id);
        sheet->name = "programme.exe";
        for (QByteArray &h : sheet->chunkHashes)
            h = Crypto::randomBytes(32);
        const auto lie = [&] {
            QJsonObject r = Protocol::Message::create(m.store->identitySeed(), m.onion, m.nick, "", nowMs(),
                                                      {{}, {}, sheet->toJson()});
            Protocol::Message::bindToGroup(r, m.store->identitySeed(), m.node->groupId());
            m.node->sendTo(c.onion, r);
        };
        lie();
        QVERIFY(drained(m, c));
        c.node->download(id); // son destinataire a même cliqué dessus
        const QString message = Protocol::Message::id(a.node->sendFile(path));
        QTRY_COMPARE(countId(c.added, message), 1);
        lie(); // et encore après
        QVERIFY(drained(m, c));
        c.node->download(id);
        QTRY_VERIFY_WITH_TIMEOUT(c.node->files().has(id), 15000);
        QCOMPARE(c.node->files().info(id)->name, QString("vacances.jpg"));
    }

    void falseSheetsServedByTheirAuthors()
    {
        // Trois fausses fiches, de trois identités qui fournissent bien leurs morceaux : démenties l'une après l'autre
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        const int size = int(Files::AutoDownloadBytes) + 100 * 1024;
        const QString path = randomFile("film.mp4", size);
        const QString message = Protocol::Message::id(a.node->sendFile(path));
        QTRY_COMPARE(countId(c.added, message), 1);
        const QString id = fileIdOf(c, message);
        const Files::FileInfo real = *a.node->files().info(id);
        std::vector<std::unique_ptr<PeerConnection>> sources;
        for (int i = 0; i < 3; ++i) {
            QList<QByteArray> chunks;
            Files::FileInfo sheet = real;
            for (int k = 0; k < sheet.chunkCount(); ++k) { // un morceau sur trois est vrai
                chunks << (k % 3 == i ? a.node->files().readChunk(id, k) : Crypto::randomBytes(int(sheet.chunkSize(k))));
                sheet.chunkHashes[k] = QCryptographicHash::hash(chunks[k], QCryptographicHash::Sha256);
            }
            const QByteArray seed = Ed25519::generateSeed();
            auto *s = new QTcpSocket;
            s->setProxy(QNetworkProxy::NoProxy);
            s->connectToHost(QHostAddress::LocalHost, c.node->port());
            sources.push_back(std::make_unique<PeerConnection>(s, true, m.store->secret(), "faux", fakeOnion(i), seed));
            PeerConnection *p = sources.back().get();
            QJsonObject lie = Protocol::Message::create(seed, fakeOnion(i), "faux", "", nowMs(), {{}, {}, sheet.toJson()});
            Protocol::Message::bindToGroup(lie, seed, m.node->groupId());
            connect(p, &PeerConnection::ready, p, [=] {
                p->send({{"t", "file-have"}, {"files", QJsonArray{QJsonObject{{"f", id}, {"have", "all"}}}}});
                p->send(lie);
            });
            connect(p, &PeerConnection::received, p, [=](const QJsonObject &o) {
                if (o.value("t").toString() == "file-want")
                    p->send({{"t", "file-chunk"}, {"f", id}, {"i", o.value("i")},
                             {"d", Protocol::toB64(chunks.value(o.value("i").toInt()))}});
            });
            QTRY_COMPARE(countId(c.added, Protocol::Message::id(lie)), 1);
        }
        c.node->download(id);
        QTRY_VERIFY_WITH_TIMEOUT(c.node->files().has(id), 30000);
        QVERIFY(c.node->files().info(id)->sameContent(real));
    }

    void badSourcesCannotBlockDownload_data()
    {
        QTest::addColumn<int>("behaviour");
        QTest::addColumn<int>("count");
        for (int n : {1, 4, 8}) {
            QTest::addRow("muettes, %d", n) << 0 << n;
            QTest::addRow("refusent et réannoncent, %d", n) << 1 << n;
            QTest::addRow("morceaux faux, %d", n) << 2 << n;
        }
    }

    void badSourcesCannotBlockDownload()
    {
        // M, sous plusieurs identités, dit avoir le fichier et ne le donne jamais : il arrive quand même de son auteur
        QFETCH(int, behaviour);
        QFETCH(int, count);
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        const QString path = randomFile("film.mp4", int(Files::AutoDownloadBytes) + 500 * 1024);
        const QString message = Protocol::Message::id(a.node->sendFile(path));
        QTRY_COMPARE(countId(c.added, message), 1);
        const QString id = fileIdOf(c, message);
        const QJsonObject all{{"t", "file-have"}, {"files", QJsonArray{QJsonObject{{"f", id}, {"have", "all"}}}}};
        std::vector<std::unique_ptr<PeerConnection>> sources;
        for (int i = 0; i < count; ++i) {
            auto *s = new QTcpSocket;
            s->setProxy(QNetworkProxy::NoProxy);
            s->connectToHost(QHostAddress::LocalHost, c.node->port());
            sources.push_back(std::make_unique<PeerConnection>(s, true, m.store->secret(), "faux", fakeOnion(i),
                                                               Ed25519::generateSeed()));
            PeerConnection *p = sources.back().get();
            connect(p, &PeerConnection::ready, p, [=] { p->send(all); });
            connect(p, &PeerConnection::received, p, [=](const QJsonObject &o) {
                if (o.value("t").toString() != "file-want" || behaviour == 0)
                    return;
                if (behaviour == 1) {
                    p->send({{"t", "file-none"}, {"f", id}});
                    p->send(all);
                } else {
                    p->send({{"t", "file-chunk"}, {"f", id}, {"i", o.value("i")},
                             {"d", Protocol::toB64(Crypto::randomBytes(Files::ChunkBytes))}});
                }
            });
            QTRY_VERIFY(c.node->isConnected(fakeOnion(i)));
        }
        QTest::qWait(100); // leurs annonces sont arrivées
        c.node->download(id);
        QTRY_VERIFY_WITH_TIMEOUT(c.node->files().has(id), 30000);
    }

    void fileRequestsGiveNothingElse()
    {
        // Demandes piégées : rien d'autre qu'un morceau d'un fichier de la conversation, et l'autre reste debout
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        auto *s = new QTcpSocket;
        s->setProxy(QNetworkProxy::NoProxy);
        s->connectToHost(QHostAddress::LocalHost, c.node->port());
        PeerConnection p(s, true, m.store->secret(), "faux", fakeOnion(1), Ed25519::generateSeed());
        int chunks = 0, answers = 0;
        connect(&p, &PeerConnection::binaryReceived, this, [&] { ++chunks; });
        connect(&p, &PeerConnection::received, this, [&](const QJsonObject &o) {
            chunks += o.value("t").toString() == "file-chunk";
            answers += o.value("t").toString() == "file-none";
        });
        QTRY_VERIFY(c.node->isConnected(fakeOnion(1)));
        const QString own = c.node->files().import(randomFile("x.bin", 1000))->id();
        for (const QJsonValue &f : {QJsonValue("../c.ini"), QJsonValue("../c.jsonl"), QJsonValue("/etc/passwd"), QJsonValue(""),
                                    QJsonValue(own + ".json"), QJsonValue(QString(64, '0')), QJsonValue(7)})
            for (const QJsonValue &i : {QJsonValue(0), QJsonValue(-1), QJsonValue(2147483647), QJsonValue(1e300)}) {
                p.send({{"t", "file-want"}, {"f", f}, {"i", i}});
                QTest::qWait(5);
            }
        for (const QJsonValue &i : {QJsonValue(-1), QJsonValue(1), QJsonValue(2147483647), QJsonValue("0")})
            p.send({{"t", "file-want"}, {"f", own}, {"i", i}});
        QTRY_VERIFY(answers > 0);
        QTest::qWait(300);
        QCOMPARE(chunks, 0);
        for (int i = 0; i < 20000; ++i) // en rafale
            p.send({{"t", "file-want"}, {"f", own}, {"i", 0}});
        QVERIFY(drained(m, c));
        QVERIFY(linked(m, c));
    }

    void fileNameCannotHideExtension()
    {
        // « photo<RLO>gpj.exe » s'affiche « photoexe.jpg »
        for (const ushort u : {0x202e, 0x202d, 0x2066, 0x2067, 0x2028, 0x0085}) {
            const QString name = Files::sanitizeName("photo" + QString(QChar(u)) + "gpj.exe");
            QVERIFY2(!name.contains(QChar(u)), QByteArray::number(u, 16).constData());
        }
    }

    // ---- Postes liés

    void nobodyClaimsTheDevicesOfAnother()
    {
        // M rattache A à sa personne, se dit un poste de A, délie A, ou parle comme un autre de ses postes
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_VERIFY(!c.store->personOf(a.onion).isEmpty() && !c.store->personOf(m.onion).isEmpty());
        const QByteArray personA = a.store->personKey(), personM = m.store->personKey();
        const QByteArray seedM = m.store->identitySeed(), personSeedM = m.store->personSeed();
        const qint64 later = nowMs() + 1000;
        QJsonObject mine = Person::createCertificate(personSeedM, seedM, a.onion, later);
        mine.insert("k", Protocol::toB64(a.store->identityKey()));
        QJsonObject his = Person::createCertificate(personSeedM, seedM, m.onion, later);
        his.insert("p", Protocol::toB64(personA));
        QJsonObject stolen = Person::createRevocation(personSeedM, a.onion, later);
        QJsonObject forged = stolen;
        forged.insert("p", Protocol::toB64(personA));
        QSignalSpy self(c.node.get(), &GroupNode::selfMessage);
        for (Peer *to : {&a, &c}) {
            m.node->sendTo(to->onion, {{"t", "devices"}, {"c", QJsonArray{mine, his}}, {"r", QJsonArray{stolen, forged}}});
            m.node->sendTo(to->onion, {{"t", "self-state"}, {"n", "pirate"}, {"nt", double(later)}});
            QVERIFY(drained(m, *to));
        }
        QCOMPARE(c.store->personOf(a.onion), personA);
        QCOMPARE(c.store->personOf(m.onion), personM);
        QVERIFY(!a.store->isMyDevice(m.onion));
        QCOMPARE(a.store->personKey(), personA);
        QCOMPARE(self.count(), 0);
    }

    void unlinkedDeviceCannotComeBack()
    {
        // Poste volé (il a la clé de personne de A), délié et exclu : avec un complice resté membre, il ne fait passer
        // aucun autre poste pour celui de A, même auprès d'un nouveau venu qui n'a jamais vu la révocation
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_VERIFY(!c.store->personOf(a.onion).isEmpty());
        const QByteArray person = a.store->personSeed();
        const QList<Fake> f = introduce(m, a, 0, 3);
        const auto present = [&](Peer &to, int i, int voucher, qint64 ts) {
            QJsonObject cert = Person::createCertificate(person, f[i].seed, f[i].onion, ts);
            if (voucher >= 0)
                Person::vouch(cert, f[voucher].seed, f[voucher].onion);
            const QJsonObject member{{"o", f[i].onion}, {"n", "faux"}, {"k", Protocol::toB64(Ed25519::publicKey(f[i].seed))}};
            m.node->sendTo(to.onion, {{"t", "members"}, {"m", QJsonArray{member}}});
            m.node->sendTo(to.onion, {{"t", "devices"}, {"c", QJsonArray{cert}}});
        };
        present(a, 0, -1, 1000); // le poste volé, tant qu'il était lié
        present(c, 0, -1, 1000);
        QTRY_VERIFY(a.store->isMyDevice(f[0].onion) && !c.store->personOf(f[0].onion).isEmpty());
        const QJsonObject revocation = Person::createRevocation(person, f[0].onion, nowMs());
        a.store->setRevocation(f[0].onion, revocation);
        a.node->publishRevocation(revocation);
        QTRY_VERIFY(c.store->isUnlinked(f[0].onion));
        QVERIFY(a.node->exclude(f[0].onion));
        QTRY_VERIFY(!c.store->isMember(f[0].onion));

        Peer &d = peer('d');
        QCOMPARE(d.node->join(invitation(c)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTRY_VERIFY(linked(c, d) && linked(m, d) && linked(a, d));
        QTRY_VERIFY(!d.store->personOf(a.onion).isEmpty());
        for (Peer *to : {&c, &d}) {
            present(*to, 0, -1, nowMs() + 5000); // lui-même, certificat plus récent
            present(*to, 1, -1, nowMs());        // un autre, sans parrain
            present(*to, 2, 0, nowMs());         // ou parrainé par lui
            QVERIFY(drained(m, *to));
            for (const Fake &x : f)
                QVERIFY2(to->store->personOf(x.onion) != a.store->personKey(), qPrintable(to->nick));
        }
    }

    void junkCertificatesCannotSilenceOthers()
    {
        // Des champs non signés gonflent le certificat de M : C le garde, et ne peut plus annoncer ceux de personne
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        const QList<Fake> fakes = introduce(m, c, 0, 2);
        for (int i = 0; i < fakes.size(); ++i) {
            QJsonObject cert =
                Person::createCertificate(Ed25519::generateSeed(), fakes[i].seed, fakes[i].onion, nowMs());
            if (i == 0)
                cert.insert("x", QString(200 * 1024, 'x'));
            else // ignoré par un décodeur base64 tolérant
                cert.insert("ps", cert.value("ps").toString() + QString(200 * 1024, '!'));
            m.node->sendTo(c.onion, {{"t", "devices"}, {"c", QJsonArray{cert}}});
        }
        QVERIFY(drained(m, c));
        Peer &d = peer('d');
        m_cut.insert({a.onion, d.onion});
        m_cut.insert({m.onion, d.onion});
        QCOMPARE(d.node->join(invitation(c)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTRY_VERIFY(linked(c, d));
        QTRY_COMPARE(d.store->personOf(c.onion), c.store->personKey());
        QTRY_COMPARE(d.store->personOf(a.onion), a.store->personKey());
    }

    void falseVoucherIsNotKept()
    {
        // M relaie le certificat d'un autre avec un faux parrain : le vrai doit pouvoir le remplacer
        mesh();
        Peer &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        const QList<Fake> f = introduce(m, c, 0, 2);
        const QByteArray person = Ed25519::generateSeed();
        const QJsonObject first = Person::createCertificate(person, f[0].seed, f[0].onion, 1000),
                          second = Person::createCertificate(person, f[1].seed, f[1].onion, 1000);
        QJsonObject bad = second, good = second;
        bad.insert("v", QJsonObject{{"o", f[0].onion}, {"s", Protocol::toB64(QByteArray(64, 'x'))}});
        Person::vouch(good, f[0].seed, f[0].onion);
        for (const QJsonObject &cert : {first, bad, good})
            m.node->sendTo(c.onion, {{"t", "devices"}, {"c", QJsonArray{cert}}});
        QVERIFY(drained(m, c));
        QVERIFY(Person::verifyVouch(c.store->certificate(f[1].onion), Ed25519::publicKey(f[0].seed)));
    }

    // ---- Un administrateur hostile

    void fullExclusionListCannotProtectAdmin()
    {
        // M, administrateur, remplit la liste des exclus d'adresses inventées : A doit pouvoir l'exclure quand même
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        QVERIFY(a.node->setAdmin(m.onion, true));
        QTRY_VERIFY(m.node->isAdmin(m.onion));
        QStringList excluded;
        for (int i = 0; i < 256; ++i)
            excluded << fakeOnion(i);
        const auto head = Governance::parse(m.store->governanceRecords().last());
        const QJsonObject full = Governance::create(m.store->identitySeed(), m.onion, &*head, head->admins, excluded,
                                                    m.store->secret(), nowMs());
        for (Peer *to : {&a, &c})
            m.node->sendTo(to->onion, {{"t", "gov"}, {"records", QJsonArray{full}}});
        QTRY_COMPARE(a.node->excludedMembers().size(), 256);
        QString error;
        QVERIFY2(a.node->exclude(m.onion, &error), qPrintable(error));
        QTRY_VERIFY(!c.store->isMember(m.onion));
        QVERIFY(c.node->excludedMembers().contains(m.onion));
        QCOMPARE(c.node->excludedMembers().size(), 256);
    }

    void longGovernanceReachesNewcomer_data()
    {
        QTest::addColumn<bool>("junk");
        QTest::newRow("longue chaîne") << false;
        QTest::newRow("champs gonflés") << true;
    }

    void longGovernanceReachesNewcomer()
    {
        // M, administrateur, fait grossir la chaîne au-delà d'une trame : un nouveau venu la reçoit quand même
        QFETCH(bool, junk);
        mesh();
        Peer &a = peer('a'), &m = peer('b'), &c = peer('c');
        QTRY_COMPARE(c.node->groupId(), m.node->groupId());
        QVERIFY(a.node->setAdmin(m.onion, true));
        QTRY_VERIFY(m.node->isAdmin(m.onion) && c.node->isAdmin(m.onion));
        auto head = Governance::parse(m.store->governanceRecords().last());
        QStringList excluded;
        for (int i = 0; i < (junk ? 0 : 200); ++i)
            excluded << fakeOnion(i);
        for (int i = 0; i < (junk ? 2 : 30); ++i) {
            QJsonObject r = Governance::create(m.store->identitySeed(), m.onion, &*head, head->admins, excluded,
                                               m.store->secret(), nowMs());
            head = Governance::parse(r);
            if (junk)
                r.insert(i == 0 ? "x" : "s", (i == 0 ? QString() : r.value("s").toString()) + QString(200 * 1024, '!'));
            for (Peer *to : {&a, &c})
                m.node->sendTo(to->onion, {{"t", "gov"}, {"records", QJsonArray{r}}});
        }
        QVERIFY(drained(m, c));
        Peer &d = peer('d');
        QCOMPARE(d.node->join(invitation(c)), GroupNode::JoinResult::Joined);
        d.node->setOnline(d.onion);
        QTRY_VERIFY(linked(c, d));
        QTRY_VERIFY(d.node->isAdmin(a.onion));
        QTRY_COMPARE(d.store->governanceRecords().size(), c.store->governanceRecords().size());
        QVERIFY(c.store->governanceRecords().size() > (junk ? 1 : 30));
    }

    // ---- Un inconnu : il n'a que l'adresse, pas le secret

    void strangerCannotHoldSockets_data()
    {
        QTest::addColumn<QByteArray>("sent");
        QTest::newRow("muet") << QByteArray();
        QTest::newRow("n'importe quoi") << frame("GET / HTTP/1.1");
        QTest::newRow("trame trop grande") << QByteArray(64, char(0xff));
        QTest::newRow("clé, sans suite") << keyFrame(KeyExchange().publicKey());
        QTest::newRow("clé, faux hello") << keyFrame(KeyExchange().publicKey()) + frame(QByteArray(200, 'x'));
    }

    void strangerCannotHoldSockets()
    {
        // Il ouvre des connexions et n'en ferme aucune : leur nombre, donc celui de nos descripteurs, reste borné (16
        // dont la conversation n'est pas connue, 16 chez elle, 16 en cours de fermeture)
        QFETCH(QByteArray, sent);
        Peer &a = peer('a');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        // Dans un fil sans boucle d'événements : il ne voit pas que nous raccrochons, et ne raccroche donc jamais
        const quint16 port = a.node->port();
        std::atomic<int> connected{0};
        std::atomic<bool> stop{false};
        std::thread stranger([&] {
            std::vector<std::unique_ptr<QTcpSocket>> clients;
            for (int i = 0; i < 200; ++i) {
                clients.push_back(std::make_unique<QTcpSocket>());
                clients.back()->setProxy(QNetworkProxy::NoProxy);
                clients.back()->connectToHost(QHostAddress::LocalHost, port);
                if (!clients.back()->waitForConnected(5000))
                    continue;
                clients.back()->write(sent);
                clients.back()->flush();
                ++connected;
            }
            while (!stop)
                QThread::msleep(10);
        });
        const bool all = QTest::qWaitFor([&] { return connected == 200; }, 20000);
        QTest::qWait(500);
        const auto held = a.node->findChildren<QTcpSocket *>().size();
        stop = true;
        stranger.join();
        QVERIFY(all);
        QVERIFY2(held <= 48, qPrintable(QStringLiteral("%1 sockets tenus ouverts").arg(held)));
        // Et un membre entre toujours
        Peer &b = peer('b');
        QCOMPARE(b.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        b.node->setOnline(b.onion);
        QTRY_VERIFY(linked(a, b));
    }

    void strangerIsNeverAdmitted()
    {
        Peer &a = peer('a');
        a.node->createGroup();
        a.node->setOnline(a.onion);
        QSignalSpy ready(a.node.get(), &GroupNode::peerReady);
        // Clés faibles : le secret partagé ne dépendrait plus de la nôtre
        QByteArray one(32, '\0'), minusOne(32, char(0xff));
        one[0] = 1;
        minusOne[0] = char(0xec);
        minusOne[31] = 0x7f;
        QList<QByteArray> openings{keyFrame(QByteArray(32, '\0')), keyFrame(one), keyFrame(minusOne),
                                   keyFrame(KeyExchange().publicKey() + QByteArray(8, 'e')),   // étiquette inventée
                                   keyFrame(KeyExchange().publicKey() + QByteArray(800, 'e')), // trop d'étiquettes
                                   keyFrame(KeyExchange().publicKey() + "abc"), frame({}), frame("P2PCHAT1")};
        for (const QByteArray &opening : std::as_const(openings)) {
            QTcpSocket s;
            s.setProxy(QNetworkProxy::NoProxy);
            s.connectToHost(QHostAddress::LocalHost, a.node->port());
            QVERIFY(s.waitForConnected(5000));
            s.write(opening);
            // Tout ce qu'il répond lui est renvoyé, clé et hello chiffré compris
            connect(&s, &QTcpSocket::readyRead, &s, [&s] { s.write(s.readAll()); });
            QTest::qWait(50);
            s.write(frame(QByteArray(64, 'h')));
            QTRY_COMPARE(s.state(), QAbstractSocket::UnconnectedState);
        }
        QCOMPARE(ready.count(), 0);
        QVERIFY(a.store->members().isEmpty());
    }

    void echoIsNotAPeer()
    {
        // C appelle A, mais tombe sur un miroir : sa propre clé et son propre hello, bien signé, lui reviennent
        QTcpServer mirror;
        mirror.setProxy(QNetworkProxy::NoProxy);
        QVERIFY(mirror.listen(QHostAddress::LocalHost));
        int echoed = 0;
        connect(&mirror, &QTcpServer::newConnection, &mirror, [&] {
            while (QTcpSocket *s = mirror.nextPendingConnection())
                connect(s, &QTcpSocket::readyRead, s, [s, &echoed] {
                    ++echoed;
                    s->write(s->readAll());
                });
        });
        Peer &a = peer('a'), &c = peer('c');
        a.node->createGroup();
        c.node->setDialer([&](const QString &) {
            auto *s = new QTcpSocket;
            s->setProxy(QNetworkProxy::NoProxy);
            s->connectToHost(QHostAddress::LocalHost, mirror.serverPort());
            return s;
        });
        QSignalSpy ready(c.node.get(), &GroupNode::peerReady);
        QCOMPARE(c.node->join(invitation(a)), GroupNode::JoinResult::Joined);
        c.node->setOnline(c.onion);
        QTRY_VERIFY(echoed >= 1);
        QTest::qWait(300);
        QCOMPARE(ready.count(), 0);
        QVERIFY(!c.node->isConnected(a.onion));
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
