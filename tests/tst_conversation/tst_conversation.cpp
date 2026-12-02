#include "avatar.h"
#include "conversation.h"
#include "crypto.h"
#include "filestore.h"
#include "godialog.h"
#include "goview.h"
#include "hazerules.h"
#include "hazeview.h"
#include "lettrodialog.h"
#include "lettroview.h"
#include "spellchecker.h"
#include "notifications.h"
#include "person.h"

#include <QApplication>
#include <QFile>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QNetworkProxy>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QSignalSpy>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <map>
#include <memory>

// Ce que la fenêtre montre d'une conversation (cf. conversation.h), sur de vrais groupes reliés en local
class TestConversation : public QObject
{
    Q_OBJECT

private:
    struct Person
    {
        QString onion, nick;
        std::unique_ptr<QSettings> settings;
        std::unique_ptr<Conversation> conv;
    };
    std::unique_ptr<QTemporaryDir> m_dir;
    std::map<char, Person> m_people;

    static GroupNode::Timing fastTiming()
    {
        GroupNode::Timing t;
        t.retryIntervalMs = 200;
        t.firstDialDelayMs = 0;
        t.redialDelayMs = 50;
        t.presenceGraceMs = 300;
        t.presenceBatchMs = 30;
        t.typingShownMs = 500;
        t.fileTickMs = 20;
        return t;
    }

    Person &person(char name)
    {
        Person &p = m_people[name];
        if (p.conv)
            return p;
        p.onion = QString(56, QLatin1Char(name)) + ".onion";
        p.nick = QStringLiteral("Membre %1").arg(QChar(name).toUpper());
        p.settings = std::make_unique<QSettings>(m_dir->filePath(QStringLiteral("%1.ini").arg(name)),
                                                 QSettings::IniFormat);
        GroupStore(*p.settings).ensureIdentity();
        GroupStore(*p.settings).setNickname(p.nick);
        p.conv = std::make_unique<Conversation>(*p.settings, QString(16, '1'),
                                                m_dir->filePath(QStringLiteral("%1.jsonl").arg(name)), fastTiming());
        GroupNode &n = p.conv->node();
        [&] { QVERIFY(n.listen()); }();
        n.setFilesDir(m_dir->filePath(QStringLiteral("%1-fichiers").arg(name)));
        n.setDialer([this](const QString &onion) {
            auto *s = new QTcpSocket;
            s->setProxy(QNetworkProxy::NoProxy);
            quint16 port = 1;
            for (auto &[k, other] : m_people)
                if (other.onion == onion && other.conv)
                    port = other.conv->node().port();
            s->connectToHost(QHostAddress::LocalHost, port);
            return s;
        });
        return p;
    }

    Invitation invitation(Person &p)
    {
        GroupStore &s = p.conv->store();
        return {s.secret(), p.onion, p.nick, s.identityKey(), p.conv->node().groupId()};
    }

    // A crée la conversation, B la rejoint
    void pair()
    {
        Person &a = person('a'), &b = person('b');
        a.conv->node().createGroup();
        a.conv->node().setOnline(a.onion);
        QCOMPARE(b.conv->node().join(invitation(a)), GroupNode::JoinResult::Joined);
        b.conv->node().setOnline(b.onion);
        QTRY_VERIFY(a.conv->node().isConnected(b.onion) && b.conv->node().isConnected(a.onion));
    }

    static bool hasSystemLine(const Conversation &c, const QString &part)
    {
        const ChatModel *m = c.view()->chatModel();
        for (int i = 0; i < m->rowCount(); ++i)
            if (m->entry(i).kind == ChatEntry::System && m->entry(i).text.contains(part))
                return true;
        return false;
    }

    static const ChatEntry *lastMessage(const Conversation &c)
    {
        const ChatModel *m = c.view()->chatModel();
        for (int i = m->rowCount() - 1; i >= 0; --i)
            if (m->entry(i).kind == ChatEntry::Message)
                return &m->entry(i);
        return nullptr;
    }

private slots:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
    }

    void cleanup()
    {
        m_people.clear();
        m_dir.reset();
    }

    void blankThenNamed()
    {
        Person &a = person('a');
        QVERIFY(a.conv->isBlank());
        QCOMPARE(a.conv->displayName(), QString("Conversation vierge"));
        a.conv->node().createGroup();
        a.conv->node().setOnline(a.onion);
        QVERIFY(!a.conv->isBlank());
        QCOMPARE(a.conv->displayName(), QString("Nouvelle conversation"));
        QVERIFY(a.conv->subtitle().contains("En attente de la première personne invitée"));

        pair();
        Person &b = person('b');
        QCOMPARE(a.conv->displayName(), b.nick); // les pseudos des membres
        QCOMPARE(b.conv->displayName(), a.nick);
        // Nom choisi par l'administrateur, le même pour tous
        QVERIFY(!b.conv->node().setSharedName("Chez A")); // pas administrateur
        QVERIFY(a.conv->node().setSharedName("Les amis"));
        QTRY_COMPARE(b.conv->displayName(), QString("Les amis"));
        QVERIFY(hasSystemLine(*b.conv, "a nommé la conversation « Les amis »"));
        // Un nom local d'une version précédente ne masque plus celui du groupe…
        b.conv->store().setName("Chez A");
        QCOMPARE(b.conv->displayName(), QString("Les amis"));
        // …et au départ, c'est le dernier nom connu qui reste
        b.conv->leave();
        QCOMPARE(b.conv->displayName(), QString("Les amis"));
    }

    void conversationAvatar()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QVERIFY(b.conv->conversationAvatar().isNull());

        // Sans image : même couleur chez chacun (tirée du groupe), bien que chacun voie un autre nom
        QTRY_COMPARE(b.conv->node().groupId(), a.conv->node().groupId());
        QVERIFY(a.conv->displayName() != b.conv->displayName());
        auto edge = [](const Conversation &c) { return c.avatarPixmap(40, 1).toImage().pixel(5, 20); };
        QCOMPARE(edge(*a.conv), edge(*b.conv));
        // Avec un nom partagé : le même rond, initiale comprise
        QVERIFY(a.conv->node().setSharedName("Les amis"));
        QTRY_COMPARE(b.conv->displayName(), QString("Les amis"));
        QCOMPARE(a.conv->avatarPixmap(40, 1).toImage(), b.conv->avatarPixmap(40, 1).toImage());

        QImage img(Avatar::Side, Avatar::Side, QImage::Format_RGB32);
        img.fill(Qt::magenta);
        QVERIFY(!b.conv->node().setConversationAvatar(Avatar::fromImage(img))); // pas administrateur
        QVERIFY(a.conv->node().setConversationAvatar(Avatar::fromImage(img)));
        QTRY_VERIFY(!b.conv->conversationAvatar().isNull());
        QCOMPARE(b.conv->conversationAvatar().size(), QSize(Avatar::Side, Avatar::Side));
        QVERIFY(hasSystemLine(*b.conv, "a changé l'avatar de la conversation"));
        QVERIFY(a.conv->node().setConversationAvatar({}));
        QTRY_VERIFY(b.conv->conversationAvatar().isNull());
        QVERIFY(hasSystemLine(*b.conv, "a retiré l'avatar de la conversation"));
        QVERIFY(a.conv->node().setConversationAvatar(Avatar::fromImage(img)));
        QTRY_VERIFY(!b.conv->conversationAvatar().isNull());
        b.conv->leave(); // quitté : l'avatar part avec le groupe
        QVERIFY(b.conv->conversationAvatar().isNull());
    }

    // Postes liés : A utilise aussi le poste d (même personne, même pseudo)
    void linkedDeviceIsMe()
    {
        pair();
        Person &a = person('a'), &b = person('b'), &d = person('d');
        d.conv->store().setPersonSeed(a.conv->store().personSeed(), a.conv->store().personSince());
        d.conv->store().setNickname(a.nick);
        // La liaison des deux postes (étape suivante) donne à a le certificat de d avant qu'il rejoigne
        d.conv->store().ensureIdentity();
        QVERIFY(a.conv->store().pinKey(d.onion, d.conv->store().identityKey(), 1) != GroupStore::Pin::Refused);
        a.conv->store().setCertificate(d.onion, ::Person::createCertificate(d.conv->store().personSeed(),
                                                                          d.conv->store().identitySeed(), d.onion, 1));
        QCOMPARE(d.conv->node().join(invitation(a)), GroupNode::JoinResult::Joined);
        d.conv->node().setOnline(d.onion);
        QTRY_VERIFY(a.conv->store().isMyDevice(d.onion));
        QTRY_COMPARE(b.conv->store().personOf(d.onion), a.conv->store().personKey());
        QTRY_VERIFY(b.conv->node().isConnected(d.onion));

        // Chez a : écrit sur d, donc de nous (à droite), mais pas modifiable d'ici ; rien à notifier
        QSignalSpy arrivedAtA(a.conv.get(), &Conversation::messagesArrived);
        QSignalSpy arrivedAtB(b.conv.get(), &Conversation::messagesArrived);
        d.conv->node().sendMessage("Depuis mon autre poste");
        QTRY_VERIFY(lastMessage(*a.conv) && lastMessage(*a.conv)->text == "Depuis mon autre poste");
        QVERIFY(lastMessage(*a.conv)->mine);
        QVERIFY(!lastMessage(*a.conv)->sentHere);
        QTRY_COMPARE(arrivedAtB.count(), 1); // pour b, un message de A comme un autre
        QVERIFY(!lastMessage(*b.conv)->mine);
        QCOMPARE(arrivedAtA.count(), 0);
        a.conv->node().sendMessage("Depuis ce poste");
        QTRY_VERIFY(lastMessage(*a.conv)->text == "Depuis ce poste");
        QVERIFY(lastMessage(*a.conv)->sentHere);

        // Une personne, deux postes : nommée une fois ; nos autres postes ne sont pas « les autres »
        QCOMPARE(b.conv->displayName(), a.nick);
        QTRY_VERIFY(b.conv->subtitle().contains("En ligne"));
        QVERIFY(!b.conv->subtitle().contains(a.nick + ", " + a.nick));
        QCOMPARE(a.conv->displayName(), b.nick);
        QVERIFY(a.conv->subtitleToolTip().contains("Vous (autre poste)"));
        QVERIFY(hasSystemLine(*a.conv, "Votre autre poste"));
    }

    void messagesPreviewAndNotifications()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QSignalSpy arrived(a.conv.get(), &Conversation::messagesArrived);
        QSignalSpy changed(a.conv.get(), &Conversation::changed);

        b.conv->node().sendMessage("Bonjour à tous");
        QTRY_COMPARE(arrived.count(), 1);
        QCOMPARE(arrived.last().at(0).toStringList().size(), 1);
        QCOMPARE(arrived.last().at(1).toString(), b.nick); // titre : l'auteur
        QCOMPARE(arrived.last().at(2).toString(), QString("Bonjour à tous"));
        QCOMPARE(arrived.last().at(4).toBool(), false); // pas pour nous en particulier
        QCOMPARE(a.conv->preview(), b.nick + " : Bonjour à tous");
        QVERIFY(changed.count() > 0);
        QCOMPARE(lastMessage(*a.conv)->author, b.nick);

        // Mention : pour nous
        b.conv->node().sendMessage("@" + a.nick + " tu es là ?");
        QTRY_COMPARE(arrived.count(), 2);
        QCOMPARE(arrived.last().at(1).toString(), b.nick + " vous a mentionné(e)");
        QCOMPARE(arrived.last().at(4).toBool(), true);
        QVERIFY(lastMessage(*a.conv)->mentionsMe);

        // Réponse à l'un de nos messages : pour nous aussi
        const QString mine = Protocol::Message::id(a.conv->node().sendMessage("Oui !"));
        QCOMPARE(a.conv->preview(), QString("Vous : Oui !"));
        QTRY_VERIFY(lastMessage(*b.conv) && lastMessage(*b.conv)->text == "Oui !");
        b.conv->node().sendMessage("Super", {mine, {}, {}});
        QTRY_COMPARE(arrived.count(), 3);
        QCOMPARE(arrived.last().at(1).toString(), b.nick + " vous a répondu");
        QCOMPARE(arrived.last().at(4).toBool(), true);
    }

    void editedAndDeletedMessages()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QString id = Protocol::Message::id(b.conv->node().sendMessage("Coucou @" + a.nick));
        QTRY_VERIFY(lastMessage(*a.conv) && lastMessage(*a.conv)->id == id);
        QVERIFY(lastMessage(*a.conv)->mentionsMe);

        QVERIFY(b.conv->node().editMessage(id, "Coucou tout le monde"));
        QTRY_COMPARE(lastMessage(*a.conv)->text, QString("Coucou tout le monde"));
        QVERIFY(lastMessage(*a.conv)->edited);
        QVERIFY(!lastMessage(*a.conv)->mentionsMe); // la mention a disparu
        QCOMPARE(a.conv->preview(), b.nick + " : Coucou tout le monde");
        QCOMPARE(lastMessage(*b.conv)->text, QString("Coucou tout le monde")); // chez l'auteur aussi

        QVERIFY(b.conv->node().deleteMessage(id));
        QTRY_VERIFY(lastMessage(*a.conv)->deleted);
        QCOMPARE(lastMessage(*a.conv)->text, QString("🚫 Message supprimé"));
        QVERIFY(!lastMessage(*a.conv)->edited);
        QCOMPARE(a.conv->preview(), b.nick + " : 🚫 Message supprimé");

        // Rechargé depuis l'historique : déjà supprimé à l'affichage
        Conversation reloaded(*a.settings, QString(16, '1'), m_dir->filePath("a.jsonl"), fastTiming());
        reloaded.node().setFilesDir(m_dir->filePath("a-fichiers-2"));
        reloaded.loadHistory();
        QVERIFY(lastMessage(reloaded) && lastMessage(reloaded)->deleted);
    }

    void moderationIsNamed()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QTRY_COMPARE(b.conv->node().groupId(), a.conv->node().groupId());
        const QString id = Protocol::Message::id(b.conv->node().sendMessage("Hors sujet"));
        QTRY_VERIFY(lastMessage(*a.conv) && lastMessage(*a.conv)->id == id);
        QVERIFY(a.conv->node().editMessage(id, "[modéré]"));
        QTRY_COMPARE(lastMessage(*b.conv)->text, QString("[modéré]"));
        QCOMPARE(lastMessage(*b.conv)->editedBy, a.nick);
        QVERIFY(lastMessage(*a.conv)->editedBy == "vous");
        QVERIFY(a.conv->node().deleteMessage(id));
        QTRY_COMPARE(lastMessage(*b.conv)->text, "🚫 Message supprimé par " + a.nick);
    }

    void unreadAndNotificationSettings()
    {
        Person &a = person('a');
        QSignalSpy changed(a.conv.get(), &Conversation::changed);
        QSignalSpy read(a.conv.get(), &Conversation::read);
        a.conv->addUnread({"m1", "m2", "m3"}, QDateTime::currentMSecsSinceEpoch());
        QCOMPARE(a.conv->unread(), 3);
        QCOMPARE(changed.count(), 1);
        a.conv->markRead();
        QCOMPARE(a.conv->unread(), 0);
        QCOMPARE(changed.count(), 2);
        QCOMPARE(read.count(), 1); // à dire à nos autres postes
        QVERIFY(a.conv->store().isRead("m2"));
        a.conv->markRead(); // déjà lu : rien de neuf
        QCOMPARE(changed.count(), 2);
        QCOMPARE(read.count(), 1);
        a.conv->markSeen({"m4"}); // arrivé sous nos yeux
        QCOMPARE(read.count(), 2);
        QVERIFY(a.conv->store().isRead("m4"));

        // Réglage propre à la conversation ; pause commune
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(a.conv->notificationsAllowed(false, 0, now));
        a.conv->store().setNotifyMode(Notifications::modeToString(Notifications::ForMe));
        QVERIFY(!a.conv->notificationsAllowed(false, 0, now));
        QVERIFY(a.conv->notificationsAllowed(true, 0, now));
        QVERIFY(!a.conv->notificationsAllowed(true, now + 60000, now));
    }

    void readOnAnotherDevice()
    {
        Person &a = person('a');
        const QString other(QStringLiteral("b").repeated(56) + ".onion");
        QSignalSpy arrived(a.conv.get(), &Conversation::messagesArrived);
        QSignalSpy read(a.conv.get(), &Conversation::read);
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        auto message = [&](const QString &id) {
            return QJsonObject{{"t", "msg"}, {"id", id}, {"a", other}, {"n", "Bob"}, {"x", "Salut"}, {"ts", double(now)}};
        };
        emit a.conv->node().messagesReceived({message("r1"), message("r2"), message("r3")}, true);
        QCOMPARE(arrived.count(), 1);
        QCOMPARE(arrived.last().at(0).toStringList(), QStringList({"r1", "r2", "r3"}));
        a.conv->addUnread({"r1", "r2", "r3"}, now);

        // Lus en partie sur un autre poste : retirés des non-lus, sans rien renvoyer à nos postes
        QVERIFY(a.conv->markReadElsewhere({"r1", "r2", "x9"}));
        QCOMPARE(a.conv->unread(), 1);
        QVERIFY(!a.conv->markReadElsewhere({"r1"})); // déjà su
        QCOMPARE(read.count(), 0);
        QVERIFY(a.conv->markReadElsewhere({"r3"}));
        QCOMPARE(a.conv->unread(), 0);

        // Arrivé ici après avoir été lu là-bas : ni compté, ni notifié
        emit a.conv->node().messagesReceived({message("x9")}, false);
        QCOMPARE(arrived.count(), 1);
        emit a.conv->node().messagesReceived({message("x9"), message("r4")}, true);
        QCOMPARE(arrived.count(), 2);
        QCOMPARE(arrived.last().at(0).toStringList(), QStringList({"r4"}));
    }

    void unreadSurvivesRestart()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QSignalSpy arrived(a.conv.get(), &Conversation::messagesArrived);
        b.conv->node().sendMessage("Un");
        QTRY_COMPARE(arrived.count(), 1);
        b.conv->node().sendMessage("Deux");
        QTRY_COMPARE(arrived.count(), 2);
        b.conv->node().sendMessage("Trois");
        QTRY_COMPARE(arrived.count(), 3);
        QStringList ids;
        for (const QList<QVariant> &args : arrived) {
            a.conv->addUnread(args.at(0).toStringList(), QDateTime::currentMSecsSinceEpoch());
            ids += args.at(0).toStringList();
        }
        QCOMPARE(a.conv->unread(), 3);
        a.conv->markReadElsewhere({ids.at(0)});

        // Relancé : les deux restants, sans le premier, lu ailleurs
        auto reopen = [&] {
            a.conv.reset();
            a.conv = std::make_unique<Conversation>(*a.settings, QString(16, '1'), m_dir->filePath("a.jsonl"),
                                                    fastTiming());
            a.conv->loadHistory();
        };
        reopen();
        QCOMPARE(a.conv->unread(), 2);
        a.conv->markRead();
        reopen();
        QCOMPARE(a.conv->unread(), 0);
    }

    void subtitleFollowsPresenceAndTyping()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QTRY_VERIFY(a.conv->subtitle().contains("En ligne"));
        QVERIFY(a.conv->subtitleToolTip().contains(b.nick.toHtmlEscaped() + " : en ligne"));
        b.conv->node().typing();
        QTRY_COMPARE(a.conv->typingText(), b.nick + " écrit…");
        QVERIFY(a.conv->subtitle().contains(b.nick + " écrit…"));
        QTRY_VERIFY(a.conv->typingText().isEmpty()); // délai d'affichage écoulé
        b.conv->node().setOffline();
        QTRY_VERIFY(a.conv->subtitle().contains("Personne n'est en ligne"));
        a.conv->leave();
        QVERIFY(a.conv->subtitle().contains("Vous avez quitté cette conversation"));
        QCOMPARE(a.conv->displayName(), b.nick); // le nom reste, même sans membres
    }

    void exclusionIsShownOnBothSides()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QTRY_COMPARE(b.conv->node().groupId(), a.conv->node().groupId());
        QSignalSpy excluded(b.conv.get(), &Conversation::excludedFromGroup);
        QVERIFY(a.conv->node().exclude(b.onion));
        QTRY_COMPARE(excluded.count(), 1);
        QCOMPARE(excluded.first().first().toString(), a.nick);
        QVERIFY(hasSystemLine(*b.conv, "vous a exclu du groupe"));
        QVERIFY(hasSystemLine(*a.conv, b.nick + " ne fait plus partie du groupe"));
        QVERIFY(hasSystemLine(*a.conv, "Nouveau secret du groupe"));
        QCOMPARE(b.conv->displayName(), a.nick); // exclu : la conversation garde son nom
    }

    void fileActionsFromTheView()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QString path = m_dir->filePath("gros.bin");
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        const QByteArray content = Crypto::randomBytes(3 * 1024 * 1024); // pas téléchargé automatiquement
        f.write(content);
        f.close();
        b.conv->node().sendFile(path);
        QTRY_VERIFY(lastMessage(*a.conv) && !lastMessage(*a.conv)->file.id.isEmpty());
        const QString id = lastMessage(*a.conv)->file.id;
        QCOMPARE(lastMessage(*a.conv)->file.state, ChatEntry::File::NotDownloaded);
        QCOMPARE(a.conv->preview(), b.nick + " : 📎 gros.bin");

        // Télécharger : géré par la conversation ; ouvrir : demandé à la fenêtre
        emit a.conv->view()->fileRequested(id, ChatView::FileAction::Download);
        QTRY_COMPARE(lastMessage(*a.conv)->file.state, ChatEntry::File::Complete);
        QSignalSpy open(a.conv.get(), &Conversation::openFileRequested);
        emit a.conv->view()->fileRequested(id, ChatView::FileAction::Open);
        QCOMPARE(open.count(), 1);
        QCOMPARE(open.first().first().toString(), id);
    }

    // ---------------------------------------------------------------- Haze

private:
    const QString HazeGame = QString::fromLatin1(Haze::GameName);

    // Notre résultat Haze du jour (publié ou en attente) : chemin et chrono
    bool hazeResult(Conversation &c, const QDate &day, QVector<int> *path, qint64 *ms)
    {
        QString payload;
        return c.dailyResult(HazeGame, day, &payload) && Haze::decodeResult(payload, path, ms);
    }

private slots:

    // Résolu par B : publié, annoncé chez A et chez B, classé ; un chemin faux n'est ni annoncé ni classé
    void hazeResultsAreAnnouncedAndRanked()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QTRY_VERIFY(b.conv->daily(HazeGame)); // identifiant de la conversation reçu
        QVERIFY(a.conv->daily(HazeGame));
        QSignalSpy ready(b.conv.get(), &Conversation::dailyChanged);
        b.conv->prepareDaily(HazeGame);
        QTRY_VERIFY(b.conv->dailyReady(HazeGame));
        const QDate today = Daily::todayUtc(QDateTime::currentMSecsSinceEpoch());
        const QVector<int> solution = Haze::rulesOf(*b.conv->daily(HazeGame)).puzzle(today).solution;

        QVector<int> wrong = solution;
        std::swap(wrong[1], wrong[2]);
        // Publié (le réseau ne juge pas), mais ignoré par chacun
        QVERIFY(b.conv->submitDaily(HazeGame, Haze::encodeResult(wrong, 1000)));
        QVERIFY(b.conv->submitDaily(HazeGame, Haze::encodeResult(solution, 83000)));
        QTRY_VERIFY(hasSystemLine(*a.conv, b.nick + " a résolu le Haze du jour en 1:23"));
        QTRY_VERIFY(hasSystemLine(*b.conv, "Vous avez résolu le Haze du jour en 1:23"));
        QVERIFY(!hasSystemLine(*a.conv, "en 0:01"));

        const QList<Daily::Result> results = a.conv->daily(HazeGame)->results(today, a.conv->dailyPlayerOf());
        QCOMPARE(results.size(), 1);
        QCOMPARE(results.first().author, b.onion);
        QVector<int> path;
        qint64 ms = 0;
        QVERIFY(hazeResult(*b.conv, today, &path, &ms));
        QCOMPARE(path, solution);
        QCOMPARE(ms, qint64(83000));
        QVERIFY(!hazeResult(*a.conv, today, &path, &ms));
        // 2 joueurs : une réussite suffit, la série commence aujourd'hui
        QCOMPARE(a.conv->daily(HazeGame)->streak(today, a.conv->node().playerCount(), a.conv->dailyPlayerOf()), 1);
        QCOMPARE(Conversation::formatDuration(3725000), QString("1:02:05"));
    }

    // Le chrono survit à un redémarrage ; un résultat hors réseau attend, puis part avec l'heure où la grille a été
    // résolue ; les résultats sont annoncés à leur date, y compris relus au démarrage
    void hazeSurvivesRestartAndOfflineSolving()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QTRY_VERIFY(b.conv->daily(HazeGame));
        const QDate today = Daily::todayUtc(QDateTime::currentMSecsSinceEpoch());
        QCOMPARE(b.conv->dailyStartedAt(HazeGame, today), qint64(0));
        b.conv->startDaily(HazeGame, today, 12345);
        b.conv->startDaily(HazeGame, today, 99999); // déjà commencée : le début ne bouge pas
        QCOMPARE(b.conv->dailyStartedAt(HazeGame, today), qint64(12345));
        QCOMPARE(b.conv->dailyStartedAt(HazeGame, today.addDays(1)), qint64(0));
        {
            Conversation again(*b.settings, QString(16, '1'), m_dir->filePath("b-bis.jsonl"));
            QCOMPARE(again.dailyStartedAt(HazeGame, today), qint64(12345));
        }

        // Hors réseau : en attente, retrouvé comme notre résultat, publié au retour du réseau
        b.conv->prepareDaily(HazeGame);
        QTRY_VERIFY(b.conv->dailyReady(HazeGame));
        const QVector<int> solution = Haze::rulesOf(*b.conv->daily(HazeGame)).puzzle(today).solution;
        b.conv->node().setOffline();
        QVERIFY(!b.conv->submitDaily(HazeGame, Haze::encodeResult(solution, 61000)));
        QVERIFY(b.conv->dailyPending(HazeGame));
        QVector<int> path;
        qint64 ms = 0;
        QVERIFY(hazeResult(*b.conv, today, &path, &ms));
        QCOMPARE(ms, qint64(61000));
        QVERIFY(a.conv->daily(HazeGame)->results(today, a.conv->dailyPlayerOf()).isEmpty());
        b.conv->node().setOnline(b.onion);
        QTRY_VERIFY(!b.conv->dailyPending(HazeGame));
        QTRY_VERIFY(hasSystemLine(*a.conv, b.nick + " a résolu le Haze du jour en 1:01"));
        QTRY_COMPARE(a.conv->daily(HazeGame)->results(today, a.conv->dailyPlayerOf()).size(), 1);

        // Redémarrage de A : l'annonce est retrouvée dans la conversation
        Conversation restarted(*a.settings, QString(16, '1'), m_dir->filePath("a.jsonl"));
        restarted.loadHistory();
        QTRY_VERIFY(hasSystemLine(restarted, b.nick + " a résolu le Haze du jour en 1:01"));
        // Et chez B, avant même que le réseau soit prêt (adresse du poste pas encore connue) : c'est le nôtre
        Conversation restartedB(*b.settings, QString(16, '1'), m_dir->filePath("b.jsonl"));
        restartedB.loadHistory();
        QTRY_VERIFY(hasSystemLine(restartedB, "Vous avez résolu le Haze du jour en 1:01"));
        QVERIFY(hazeResult(restartedB, today, &path, &ms));
    }

    // ---------------------------------------------------------------- Lettro

    // B trouve en 2 essais, A ne trouve pas : annoncé chez chacun, classé (la réussite d'abord)
    void lettroIsAnnouncedAndRanked()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QString game = QString::fromLatin1(Lettro::GameName);
        QTRY_VERIFY(b.conv->daily(game) && a.conv->daily(game));
        QVERIFY(Conversation::dailyGames().contains(game));
        const QDate today = Daily::todayUtc(QDateTime::currentMSecsSinceEpoch());
        const QString word = static_cast<Lettro::Rules &>(b.conv->daily(game)->rules()).word(today);
        const QString other = word == "ARBRE" ? "TERRE" : "ARBRE";
        QVERIFY(b.conv->submitDaily(game, Lettro::encodeResult({other, word}, 30000)));
        QStringList missed; // six essais manqués (QStringList(6, …) : Qt 6 seulement)
        for (int i = 0; i < Lettro::MaxGuesses; ++i)
            missed << other;
        QVERIFY(a.conv->submitDaily(game, Lettro::encodeResult(missed, 90000)));
        QTRY_VERIFY(hasSystemLine(*a.conv, b.nick + " a trouvé le Lettro du jour en 2 essai"));
        QTRY_VERIFY(hasSystemLine(*a.conv, "Vous n'avez pas trouvé le Lettro du jour"));
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " n'a pas trouvé le Lettro du jour"));
        QTRY_COMPARE(a.conv->daily(game)->results(today, a.conv->dailyPlayerOf()).size(), 2);
        const QList<Daily::Result> results = a.conv->daily(game)->results(today, a.conv->dailyPlayerOf());
        QCOMPARE(results[0].author, b.onion);
        QCOMPARE(results[0].score.rank, 2);
        QVERIFY(!results[1].score.solved);
        // Une réussite sur deux joueurs suffit à la série ; Haze n'en est pas touché
        QCOMPARE(a.conv->daily(game)->streak(today, 2, a.conv->dailyPlayerOf()), 1);
        QVERIFY(a.conv->daily(HazeGame)->results(today, a.conv->dailyPlayerOf()).isEmpty());
    }

    // Fenêtre fermée en pleine partie : les essais sont retrouvés à la réouverture, puis effacés une fois finie
    void lettroResumesAnUnfinishedGame()
    {
        pair();
        Person &b = person('b');
        const QString game = QString::fromLatin1(Lettro::GameName);
        QTRY_VERIFY(b.conv->daily(game));
        const QDate today = Daily::todayUtc(QDateTime::currentMSecsSinceEpoch());
        const QString word = static_cast<Lettro::Rules &>(b.conv->daily(game)->rules()).word(today);
        const QString other = word == "ARBRE" ? "TERRE" : "ARBRE";
        auto play = [](LettroView *view, const QString &guess) {
            for (const QChar c : guess)
                view->type(c);
            view->submit();
        };
        {
            LettroDialog dialog(*b.conv);
            LettroView *view = dialog.findChild<LettroView *>();
            QVERIFY(view);
            QTRY_VERIFY(!view->isHidden()); // données du jour prêtes
            play(view, other);
            play(view, other);
            QCOMPARE(view->guesses().size(), 2);
        }
        QCOMPARE(b.conv->dailyProgress(game, today), other + ',' + other);
        QVERIFY(b.conv->dailyProgress(game, today.addDays(1)).isEmpty()); // un autre jour : rien
        {
            LettroDialog dialog(*b.conv);
            LettroView *view = dialog.findChild<LettroView *>();
            QTRY_VERIFY(!view->isHidden());
            QCOMPARE(view->guesses(), QStringList({other, other}));
            play(view, word);
            QVERIFY(view->finishedGame());
        }
        QVERIFY(b.conv->dailyProgress(game, today).isEmpty());
        QString payload;
        QVERIFY(b.conv->dailyResult(game, today, &payload));
        QStringList guesses;
        qint64 ms = 0;
        QVERIFY(Lettro::decodeResult(payload, &guesses, &ms));
        QCOMPARE(guesses, QStringList({other, other, word}));

        // Partie d'hier en cours : ignorée aujourd'hui
        b.conv->setDailyProgress(game, today.addDays(-1), other);
        QVERIFY(b.conv->dailyProgress(game, today).isEmpty());
    }

    // ---------------------------------------------------------------- Go

    // A défie B, B accepte, chacun joue à son tour, A abandonne : annoncé des deux côtés, retrouvé au redémarrage
    void goMatchBetweenTwoMembers()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QSignalSpy changed(b.conv.get(), &Conversation::goChanged);
        const QString bob = a.conv->node().playerOf(b.onion);
        QVERIFY(a.conv->challengeGo(a.conv->dailyPlayer(), 9, Go::Stone::Black).isEmpty()); // soi-même
        QVERIFY(a.conv->challengeGo(bob, 10, Go::Stone::Black).isEmpty());                  // 9, 13 ou 19
        const QString id = a.conv->challengeGo(bob, 9, Go::Stone::Black);
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY(hasSystemLine(*a.conv, "Vous défiez " + b.nick + " au go (9×9)"));
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " vous défie au go (9×9)"));
        QTRY_VERIFY(changed.count() > 0);
        QCOMPARE(b.conv->goMatch(id).status, Go::Match::Status::Proposed);
        QVERIFY(!b.conv->playGo(id, Go::pointFromText(9, "E5"))); // pas encore acceptée
        QVERIFY(!a.conv->answerGo(id, true));                    // c'est à B d'accepter
        QVERIFY(b.conv->answerGo(id, true));
        QTRY_COMPARE(a.conv->goMatch(id).status, Go::Match::Status::Playing);
        QTRY_VERIFY(hasSystemLine(*a.conv, "La partie de go commence : vous avec les noirs, " + b.nick));

        QVERIFY(!b.conv->playGo(id, Go::pointFromText(9, "E5"))); // les noirs commencent
        QVERIFY(a.conv->playGo(id, Go::pointFromText(9, "E5")));
        QTRY_COMPARE(b.conv->goMatch(id).moveIds.size(), 1);
        QVERIFY(!b.conv->playGo(id, Go::pointFromText(9, "E5"))); // occupé
        QVERIFY(b.conv->playGo(id, Go::pointFromText(9, "D5")));
        QTRY_COMPARE(a.conv->goMatch(id).moveIds.size(), 2);
        const Go::Match seen = a.conv->goMatch(id);
        QCOMPARE(seen.game.at(Go::pointFromText(9, "D5")), Go::Stone::White);
        QCOMPARE(seen.toMove(), a.conv->dailyPlayer());
        QCOMPARE(a.conv->goPlayerName(seen, bob), b.nick);
        QCOMPARE(a.conv->goMatches().size(), 1);

        QVERIFY(a.conv->resignGo(id));
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " abandonne la partie de go : vous gagnez"));
        QTRY_VERIFY(hasSystemLine(*a.conv, "Vous abandonnez la partie de go : " + b.nick + " gagne"));
        QVERIFY(!a.conv->playGo(id, Go::pointFromText(9, "C3"))); // finie
        QVERIFY(!b.conv->resignGo(id));

        Conversation restarted(*b.settings, QString(16, '1'), m_dir->filePath("b.jsonl"));
        restarted.loadHistory();
        QTRY_VERIFY(hasSystemLine(restarted, a.nick + " abandonne la partie de go : vous gagnez"));
        const Go::Match again = restarted.goMatch(id);
        QCOMPARE(again.status, Go::Match::Status::Finished);
        QCOMPARE(again.winner(), Go::Stone::White);
        QCOMPARE(again.moveIds, seen.moveIds);
    }

    // La fenêtre suit la partie : accepter, jouer à la souris, passer, jouer au clavier
    void goDialogFollowsTheMatch()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QString id = a.conv->challengeGo(a.conv->node().playerOf(b.onion), 9, Go::Stone::Black);
        QVERIFY(!id.isEmpty());
        QTRY_COMPARE(b.conv->goMatches().size(), 1);
        auto button = [](GoDialog &d, const QString &text) {
            for (QPushButton *p : d.findChildren<QPushButton *>())
                if (p->text() == text)
                    return p;
            return static_cast<QPushButton *>(nullptr);
        };
        auto click = [](GoView *view, const QString &point) {
            QTest::mouseClick(view, Qt::LeftButton, {}, view->pointCenter(Go::pointFromText(9, point)).toPoint());
        };
        GoDialog da(*a.conv), db(*b.conv);
        da.show();
        db.show();
        QCOMPARE(db.currentId(), id);
        QVERIFY(button(db, "Accepter") && button(db, "Accepter")->isVisible());
        QVERIFY(!button(da, "Accepter")->isVisible());    // le défi est à B
        QVERIFY(button(da, "Retirer le défi")->isVisible()); // A peut le retirer
        QVERIFY(!da.view()->interactive());
        QTest::mouseClick(button(db, "Accepter"), Qt::LeftButton);
        QTRY_VERIFY(da.view()->interactive()); // A a les noirs
        QVERIFY(!db.view()->interactive());

        click(da.view(), "E5");
        QTRY_COMPARE(db.view()->game().at(Go::pointFromText(9, "E5")), Go::Stone::Black);
        QVERIFY(!da.view()->interactive());
        QTRY_VERIFY(db.view()->interactive());
        click(db.view(), "E5"); // occupé : rien
        QCOMPARE(b.conv->goMatch(id).moveIds.size(), 1);
        QTest::mouseClick(button(db, "Passer"), Qt::LeftButton);
        QTRY_VERIFY(da.view()->interactive());
        QCOMPARE(a.conv->goMatch(id).moveIds.size(), 2);

        // Clavier : le curseur part du centre (occupé), une flèche, Entrée
        da.view()->setFocus();
        QTest::keyClick(da.view(), Qt::Key_Right);
        QTest::keyClick(da.view(), Qt::Key_Return);
        QTRY_COMPARE(b.conv->goMatch(id).game.at(Go::pointFromText(9, "F5")), Go::Stone::Black);
        QTRY_VERIFY(button(db, "Abandonner")->isVisible());
    }

    // Deux passes : B reprend ; deux passes encore ; A marque la pierre blanche morte et le propose, B l'accepte
    void goCountingBetweenTwoMembers()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QString id = a.conv->challengeGo(a.conv->node().playerOf(b.onion), 9, Go::Stone::Black);
        QTRY_COMPARE(b.conv->goMatches().size(), 1);
        QVERIFY(b.conv->answerGo(id, true));
        QTRY_COMPARE(a.conv->goMatch(id).status, Go::Match::Status::Playing);
        auto play = [&](Person &p, const QString &point) {
            const int n = int(p.conv->goMatch(id).moveIds.size());
            QVERIFY(p.conv->playGo(id, Go::pointFromText(9, point)));
            QTRY_COMPARE(a.conv->goMatch(id).moveIds.size(), n + 1);
            QTRY_COMPARE(b.conv->goMatch(id).moveIds.size(), n + 1);
        };
        play(a, "E5");
        play(b, "C3");
        play(a, "pass");
        play(b, "pass");
        QTRY_VERIFY(hasSystemLine(*a.conv, "deux passes de suite, place au décompte"));
        QCOMPARE(a.conv->goMatch(id).status, Go::Match::Status::Counting);
        QVERIFY(!a.conv->playGo(id, Go::pointFromText(9, "D4")));
        QVERIFY(b.conv->resumeGo(id));
        QTRY_COMPARE(a.conv->goMatch(id).status, Go::Match::Status::Playing);
        QTRY_VERIFY(hasSystemLine(*a.conv, b.nick + " reprend la partie de go"));
        QCOMPARE(a.conv->goMatch(id).toMove(), a.conv->dailyPlayer()); // B a passé en dernier
        play(a, "pass");
        play(b, "pass");
        QTRY_COMPARE(b.conv->goMatch(id).status, Go::Match::Status::Counting);

        auto button = [](GoDialog &d, const QString &text) {
            for (QPushButton *p : d.findChildren<QPushButton *>())
                if (p->text() == text)
                    return p;
            return static_cast<QPushButton *>(nullptr);
        };
        GoDialog da(*a.conv), db(*b.conv);
        da.show();
        db.show();
        QVERIFY(button(da, "Reprendre la partie")->isVisible());
        QVERIFY(button(da, "Proposer ce décompte")->isVisible());
        QVERIFY(!button(da, "Passer")->isVisible());
        const int c3 = Go::pointFromText(9, "C3");
        QTest::mouseClick(da.view(), Qt::LeftButton, {}, da.view()->pointCenter(c3).toPoint());
        QCOMPARE(da.view()->dead(), QSet<int>({c3}));
        QTest::mouseClick(button(da, "Proposer ce décompte"), Qt::LeftButton);
        QVERIFY(!button(da, "Proposer ce décompte")); // « Proposé : en attente de … »
        QTRY_COMPARE(b.conv->goMatch(id).proposals.size(), 1);
        QTRY_COMPARE(db.view()->dead(), QSet<int>({c3})); // la proposition de A, montrée d'office
        QPushButton *agree = button(db, "Accepter ce décompte");
        QVERIFY(agree && agree->isVisible());
        QTest::mouseClick(agree, Qt::LeftButton);
        QTRY_COMPARE(a.conv->goMatch(id).status, Go::Match::Status::Finished);
        const Go::Match done = a.conv->goMatch(id);
        QCOMPARE(done.end, Go::Match::End::Count);
        QCOMPARE(done.score.black, 162); // tout le goban
        QCOMPARE(done.score.white, Go::DefaultKomiHalves);
        QTRY_VERIFY(hasSystemLine(*a.conv, "Partie de go finie : vous gagnez de"));
        QTRY_VERIFY(hasSystemLine(*b.conv, "Partie de go finie : " + a.nick + " gagne de"));
        QTRY_VERIFY(!button(db, "Accepter ce décompte") || !button(db, "Accepter ce décompte")->isVisible());
    }

    // B n'a pas joué depuis 4 jours (délai : 3) : A réclame la victoire depuis la fenêtre ; annoncé des deux côtés
    void goTimeoutBetweenTwoMembers()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QVERIFY(a.conv->challengeGo(a.conv->node().playerOf(b.onion), 9, Go::Stone::Black, 2).isEmpty()); // 1, 3, 7
        const QString id = a.conv->challengeGo(a.conv->node().playerOf(b.onion), 9, Go::Stone::Black);
        QTRY_COMPARE(b.conv->goMatches().size(), 1);
        QVERIFY(b.conv->answerGo(id, true));
        QTRY_COMPARE(a.conv->goMatch(id).status, Go::Match::Status::Playing);
        QVERIFY(!a.conv->claimGoTimeout(id)); // c'est à A de jouer
        // Le coup de A, joué il y a 4 jours (cf. GroupNode::sendGameRecord : l'heure du coup)
        const qint64 fourDaysAgo = QDateTime::currentMSecsSinceEpoch() - 4 * Go::DayMs;
        QVERIFY(!a.conv->node()
                     .sendGameRecord(QString::fromLatin1(Go::GameName), id, QString::fromLatin1(Go::Kind::Move),
                                     Go::encodeMove(1, QString(), 9, Go::pointFromText(9, "E5")), fourDaysAgo)
                     .isEmpty());
        QTRY_COMPARE(b.conv->goMatch(id).moveIds.size(), 1);
        QVERIFY(!b.conv->claimGoTimeout(id)); // c'est B qui est en retard

        GoDialog da(*a.conv);
        da.show();
        QPushButton *claim = nullptr;
        for (QPushButton *p : da.findChildren<QPushButton *>())
            if (p->text() == "Réclamer la victoire")
                claim = p;
        QVERIFY(claim && claim->isVisible());
        QTest::mouseClick(claim, Qt::LeftButton);
        QTRY_COMPARE(b.conv->goMatch(id).status, Go::Match::Status::Finished);
        QCOMPARE(b.conv->goMatch(id).end, Go::Match::End::Timeout);
        QTRY_VERIFY(hasSystemLine(*b.conv, "Délai dépassé : vous perdez la partie de go contre " + a.nick));
        QTRY_VERIFY(hasSystemLine(*a.conv, b.nick + " n'a pas joué à temps, vous gagnez la partie de go"));
        QVERIFY(!claim->isVisible());
    }

    // A organise, B s'inscrit depuis la fenêtre, C par la conversation ; A lance : trois parties, classement, vainqueur
    void goTournamentBetweenThreeMembers()
    {
        pair();
        Person &a = person('a'), &b = person('b'), &c = person('c');
        QCOMPARE(c.conv->node().join(invitation(a)), GroupNode::JoinResult::Joined);
        c.conv->node().setOnline(c.onion);
        QTRY_VERIFY(c.conv->node().isConnected(a.onion) && c.conv->node().isConnected(b.onion));

        QVERIFY(a.conv->createGoTournament("  ", 9, 3).isEmpty()); // un nom
        const QString id = a.conv->createGoTournament("Décembre", 9, 3);
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " organise le tournoi de go « Décembre » (9×9)"));
        QTRY_VERIFY(!c.conv->goTournament(id).id.isEmpty());
        QVERIFY(!a.conv->startGoTournament(id)); // seul inscrit

        GoDialog db(*b.conv);
        db.show();
        QVERIFY(db.showsTournament());
        auto button = [](GoDialog &d, const QString &text) {
            for (QPushButton *p : d.findChildren<QPushButton *>())
                if (p->text() == text && p->isVisible())
                    return p;
            return static_cast<QPushButton *>(nullptr);
        };
        QVERIFY(button(db, "S'inscrire"));
        QVERIFY(!button(db, "Lancer le tournoi")); // pas l'organisateur
        QTest::mouseClick(button(db, "S'inscrire"), Qt::LeftButton);
        QTRY_VERIFY(button(db, "Se désinscrire"));
        QVERIFY(c.conv->joinGoTournament(id, true));
        QVERIFY(!c.conv->joinGoTournament(id, true)); // déjà inscrit
        QTRY_COMPARE(a.conv->goTournament(id).entrants.size(), 3);
        QVERIFY(!b.conv->startGoTournament(id)); // seul l'organisateur lance
        QVERIFY(a.conv->startGoTournament(id));
        QTRY_VERIFY(hasSystemLine(*c.conv, "Le tournoi de go « Décembre » commence : 3 joueurs, 3 parties"));
        QTRY_COMPARE(b.conv->goTournament(id).status, Go::Tournament::Status::Running);
        QVERIFY(!c.conv->joinGoTournament(id, false)); // lancé

        const Go::Tournament t = a.conv->goTournament(id);
        QCOMPARE(t.players.size(), 3);
        QCOMPARE(t.players.first(), a.conv->dailyPlayer()); // l'organisateur d'abord
        QTRY_COMPARE(c.conv->goMatches().size(), 3);
        // Chacun abandonne ce qu'il faut : A bat B et C, B bat C
        auto loserOf = [&](const QString &matchId, Person &loser) {
            QTRY_VERIFY(loser.conv->goMatch(matchId).status == Go::Match::Status::Playing);
            QVERIFY(loser.conv->resignGo(matchId));
        };
        const QString pa = a.conv->dailyPlayer(), pb = b.conv->dailyPlayer(), pc = c.conv->dailyPlayer();
        auto matchOf = [&](const QString &x, const QString &y) {
            for (const QString &mid : t.matchIds) {
                const Go::Match m = a.conv->goMatch(mid);
                if ((m.black == x && m.white == y) || (m.black == y && m.white == x))
                    return mid;
            }
            return QString();
        };
        loserOf(matchOf(pa, pb), b);
        loserOf(matchOf(pa, pc), c);
        QTRY_COMPARE(a.conv->goTournament(id).standings.first().points, 2);
        QCOMPARE(a.conv->goTournament(id).status, Go::Tournament::Status::Running);
        loserOf(matchOf(pb, pc), c);
        QTRY_COMPARE(b.conv->goTournament(id).status, Go::Tournament::Status::Finished);
        QTRY_VERIFY(hasSystemLine(*b.conv, "Tournoi de go « Décembre » fini : " + a.nick + " le gagne"));
        QTRY_VERIFY(hasSystemLine(*a.conv, "Tournoi de go « Décembre » fini : vous le gagnez"));
        const Go::Tournament done = b.conv->goTournament(id);
        QCOMPARE(done.winners, QStringList({pa}));
        QCOMPARE(done.standings[1].player, pb);

        db.select(id, true);
        auto *table = db.findChild<QTableWidget *>();
        QVERIFY(table);
        QTRY_COMPARE(table->rowCount(), 3);
        QCOMPARE(table->item(0, 1)->text(), a.nick);
        QCOMPARE(table->item(0, 2)->text(), QString("2"));
        QCOMPARE(table->item(1, 1)->text(), QString("Vous"));
    }

    // Un nom piégé (balises, %1) s'affiche tel qu'il a été tapé : jamais interprété, ni décalé par les arguments
    void goNamesAreShownAsTyped()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QString name = "%1 <b>gras</b> %2";
        const QString id = a.conv->createGoTournament(name, 9, 3);
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " organise le tournoi de go « " + name + " » (9×9)"));

        GoDialog db(*b.conv);
        db.show();
        QVERIFY(db.showsTournament());
        bool listed = false;
        for (QListWidget *list : db.findChildren<QListWidget *>())
            for (int i = 0; i < list->count(); ++i)
                listed = listed || list->item(i)->text().startsWith("🏆 " + name + "\n9×9 · ");
        QVERIFY(listed);
        bool titled = false, organizer = false;
        for (QLabel *label : db.findChildren<QLabel *>()) {
            if (label->text().contains(name.toHtmlEscaped() + "</b> · 9×9")) {
                QCOMPARE(label->textFormat(), Qt::RichText);
                titled = true;
            }
            if (label->text().contains("Organisé par " + a.nick)) {
                QCOMPARE(label->textFormat(), Qt::PlainText); // les pseudos ne sont jamais du HTML
                organizer = true;
            }
        }
        QVERIFY(titled);
        QVERIFY(organizer);
    }

    // Goban seul : un clic joue là où c'est permis (et à notre tour), le clavier déplace le curseur dans les bords,
    // le marquage prend tout le groupe
    void goViewFollowsMouseAndKeyboard()
    {
        auto at = [](const char *text) {
            bool ok = false;
            const int p = Go::pointFromText(9, text, &ok);
            Q_ASSERT(ok);
            return p;
        };
        Go::Game game(9);
        QVERIFY(game.play(at("E5")));
        QVERIFY(game.play(at("A1")));
        QVERIFY(game.play(at("E6"))); // groupe noir E5-E6 ; aux blancs
        GoView view;
        view.resize(400, 400);
        view.setGame(game);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QSignalSpy clicked(&view, &GoView::pointClicked);
        QSignalSpy deadChanged(&view, &GoView::deadChanged);
        auto click = [&view](int point) {
            QTest::mouseClick(&view, Qt::LeftButton, {}, view.pointCenter(point).toPoint());
        };

        click(at("F5")); // pas à nous
        QCOMPARE(clicked.size(), 0);
        view.setInteractive(true);
        click(at("E5")); // occupé
        QTest::mouseClick(&view, Qt::LeftButton, {}, QPoint(2, 2)); // hors du goban
        QTest::mouseClick(&view, Qt::RightButton, {}, view.pointCenter(at("F5")).toPoint());
        QCOMPARE(clicked.size(), 0);
        click(at("F5"));
        QCOMPARE(clicked.size(), 1);
        QCOMPARE(clicked.takeFirst().at(0).toInt(), at("F5"));

        // Clavier : le curseur part du centre (E5, occupé), reste dans le goban
        view.setFocus();
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(clicked.size(), 0);
        QTest::keyClick(&view, Qt::Key_Right);
        QTest::keyClick(&view, Qt::Key_Space);
        QCOMPARE(clicked.takeFirst().at(0).toInt(), at("F5"));
        QTest::keyClick(&view, Qt::Key_Up);
        for (int i = 0; i < 20; ++i)
            QTest::keyClick(&view, Qt::Key_Left);
        QTest::keyClick(&view, Qt::Key_Enter);
        QCOMPARE(clicked.takeFirst().at(0).toInt(), at("A6"));

        // Marquage : tout le groupe, puis démarqué ; une intersection vide ne marque rien
        view.setInteractive(false);
        view.setCounting(true);
        view.setMarking(true);
        click(at("E6"));
        QCOMPARE(view.dead(), QSet<int>({at("E5"), at("E6")}));
        QCOMPARE(deadChanged.size(), 1);
        click(at("C3"));
        QCOMPARE(deadChanged.size(), 1);
        click(at("E5"));
        QVERIFY(view.dead().isEmpty());
        QCOMPARE(clicked.size(), 0); // marquer n'est pas jouer
        view.setMarking(false);
        click(at("A1"));
        QCOMPARE(deadChanged.size(), 2);

        // Goban plus petit : le curseur hors du goban est oublié, pas de point au-delà
        view.setGame(Go::Game(5));
        view.setInteractive(true);
        QTest::keyClick(&view, Qt::Key_Return); // repart du centre (C3), libre
        QCOMPARE(clicked.takeFirst().at(0).toInt(), 12);
    }

    // Saisie au clavier : accents ignorés, 5 lettres, mots inconnus refusés, partie finie au mot ou au 6e essai
    void lettroViewFollowsTheKeyboard()
    {
        LettroView view;
        view.setWord("ECOLE");
        QStringList refused;
        view.setValidator([](const QString &g) { return g != "ZZZZZ"; });
        connect(&view, &LettroView::rejected, this, [&](const QString &r) { refused << r; });
        QSignalSpy finished(&view, &LettroView::finished);
        QTest::keyClicks(&view, "arb");
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(refused.size(), 1); // trop court
        QTest::keyClicks(&view, "rez"); // la 6e lettre est ignorée
        QCOMPARE(view.current(), QString("ARBRE"));
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(view.guesses(), QStringList({"ARBRE"}));
        QTest::keyClicks(&view, "zzzzz");
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(refused.size(), 2); // pas dans le dictionnaire
        for (int i = 0; i < 5; ++i)
            QTest::keyClick(&view, Qt::Key_Backspace);
        QVERIFY(view.current().isEmpty());
        for (const QChar c : QStringLiteral("école")) { // QTest::keyClicks : ASCII seulement
            QKeyEvent press(QEvent::KeyPress, 0, Qt::NoModifier, QString(c));
            QApplication::sendEvent(&view, &press);
        }
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.first().first().toBool(), true);
        QTest::keyClicks(&view, "terre"); // finie : plus rien ne bouge
        QVERIFY(view.current().isEmpty());

        LettroView lost;
        lost.setWord("ECOLE");
        QSignalSpy lostSpy(&lost, &LettroView::finished);
        for (int i = 0; i < Lettro::MaxGuesses; ++i) {
            QTest::keyClicks(&lost, "arbre");
            QTest::keyClick(&lost, Qt::Key_Return);
        }
        QCOMPARE(lostSpy.count(), 1);
        QCOMPARE(lostSpy.first().first().toBool(), false);
    }

    // Dictionnaire français (s'il est installé) : accents ignorés, mots inventés refusés ; sans lui, tout passe
    void lettroUsesTheFrenchDictionary()
    {
        QVERIFY(LettroDialog::known(nullptr, "ZZZZZ"));
        const QString dic = SpellChecker::findDictionary("fr");
        if (!SpellChecker::supported() || dic.isEmpty())
            QSKIP("pas de dictionnaire français ici");
        SpellChecker spell;
        QVERIFY(spell.load(dic));
        QVERIFY(LettroDialog::known(&spell, "ECOLE")); // « école »
        QVERIFY(LettroDialog::known(&spell, "CHATS"));
        QVERIFY(!LettroDialog::known(&spell, "ZQXWV"));
    }

    // La grille se trace au clavier (comme à la souris : de case voisine en case voisine) ; résolue, elle se fige
    void hazeViewFollowsThePath()
    {
        const Haze::Puzzle puzzle = Haze::generate(7);
        HazeView view;
        view.setPuzzle(puzzle);
        QSignalSpy solved(&view, &HazeView::solved);
        auto press = [&](int from, int to) {
            const int d = to - from;
            QTest::keyClick(&view, d == 1    ? Qt::Key_Right
                                   : d == -1 ? Qt::Key_Left
                                   : d > 0   ? Qt::Key_Down
                                             : Qt::Key_Up);
        };
        QTest::keyClick(&view, Qt::Key_Right); // première flèche : départ sur le 1
        QCOMPARE(view.path(), QVector<int>({puzzle.solution.first()}));
        for (int i = 1; i < 5; ++i)
            press(puzzle.solution[i - 1], puzzle.solution[i]);
        QCOMPARE(view.path().size(), 5);
        QTest::keyClick(&view, Qt::Key_Backspace);
        QCOMPARE(view.path().size(), 4);
        press(puzzle.solution[3], puzzle.solution[2]); // retour sur l'avant-dernière : effacée
        QCOMPARE(view.path().size(), 3);
        for (int i = 3; i < puzzle.solution.size(); ++i)
            press(puzzle.solution[i - 1], puzzle.solution[i]);
        QCOMPARE(solved.count(), 1);
        QCOMPARE(view.path(), puzzle.solution);
        QTest::keyClick(&view, Qt::Key_Backspace); // résolue : plus rien ne bouge
        QCOMPARE(view.path(), puzzle.solution);

        // Lecture seule : un chemin affiché ne se modifie pas
        HazeView shown;
        shown.setPuzzle(puzzle);
        shown.setReadOnly(true);
        QTest::keyClick(&shown, Qt::Key_Right);
        QVERIFY(shown.path().isEmpty());
    }
};

int main(int argc, char *argv[])
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    TestConversation t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_conversation.moc"
