#include "avatar.h"
#include "conversation.h"
#include "crypto.h"
#include "filestore.h"
#include "scriptdailydialog.h"
#include "scriptrules.h"
#include "appinstall.h"
#include "appsharing.h"
#include "apptable.h"
#include "gamerecord.h"
#include "appview.h"
#include "touchmode.h"
#include "library.h"
#include "package.h"
#include "packagedialog.h"
#include "packageapp.h"
#include "script.h"
#include "spellchecker.h"
#include "notifications.h"
#include "person.h"
#include "plainbox.h"

#include <QApplication>
#include <QBuffer>
#include <QElapsedTimer>
#include <QFile>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QNetworkProxy>
#include <QTimer>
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
// Une application de test pour PackageDialog : des notes, ajoutées par une action (hors réseau : refusée)
class NotesHost : public PackageHost
{
public:
    QJsonArray notes, requests;
    bool online = true;
    QJsonObject state() const override { return {{"notes", notes}}; }
    QJsonObject context() const override
    {
        return {{"me", "A"}, {"members", QJsonArray{QJsonObject{{"player", "B"}, {"name", "Bob"}}}}};
    }
    QString act(const QJsonObject &request) override
    {
        requests << request;
        if (!online || request.value("type") != "add")
            return {};
        notes << request.value("text");
        emit changed();
        return QString("n%1").arg(notes.size());
    }
};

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
    // L'horloge des jeux (cf. Conversation::setClock) : midi UTC du jour, ou maintenant s'il est plus tard (un résultat
    // daté d'avant l'arrivée d'un membre ne lui parvient pas, cf. History::cutoffFor), puis le temps qui passe. Aucun
    // test ne passe minuit sans le vouloir (sauf lancé dans la dernière minute du jour UTC) ; passToNextDay en passe un
    qint64 m_clockBase = 0, m_clockShift = 0;
    QElapsedTimer m_clockRun;

    qint64 clock() const { return m_clockBase + m_clockShift + m_clockRun.elapsed(); }
    QDate testDay() const { return Daily::todayUtc(clock()); }
    void passToNextDay() { m_clockShift += 24LL * 3600 * 1000; }
    // Le réseau date un enregistrement au plus tard maintenant (cf. GroupNode::sendGameRecord) : un test qui passe des
    // jours commence dans le passé
    void startDaysAgo(int days) { m_clockShift = -days * 24LL * 3600 * 1000; }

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
        p.conv->setClock([this] { return clock(); });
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

    // A, B et C dans la même conversation
    void trio()
    {
        pair();
        Person &a = person('a'), &b = person('b'), &c = person('c');
        QCOMPARE(c.conv->node().join(invitation(a)), GroupNode::JoinResult::Joined);
        c.conv->node().setOnline(c.onion);
        QTRY_VERIFY(c.conv->node().isConnected(a.onion) && c.conv->node().isConnected(b.onion));
    }

    // Une app installée, signée par A : son archive et le paquet vérifié
    std::pair<QByteArray, Apps::Package> minesVariant(const QString &id, int version = 1, const QByteArray &patch = {})
    {
        QMap<QString, QByteArray> files = Apps::Package::filesOf(":/apps/mines");
        files["app.js"] += "\n" + patch + "\n";
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("id", id);
        m.insert("name", id);
        m.insert("version", version);
        files.insert("manifest.json", QJsonDocument(m).toJson());
        const QByteArray archive = Apps::Package::pack(files, person('a').conv->store().personSeed());
        return {archive, *Apps::Package::fromArchive(archive)};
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
        const QDateTime now = QDateTime::currentDateTimeUtc();
        m_clockBase = qMax(QDateTime(now.date(), QTime(12, 0), Qt::UTC).toMSecsSinceEpoch(), now.toMSecsSinceEpoch());
        m_clockShift = 0;
        m_clockRun.start();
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
        emit a.conv->view()->fileRequested(id, ChatView::FileAction::Open, "gros.bin");
        QCOMPARE(open.count(), 1);
        QCOMPARE(open.first().first().toString(), id);
        QCOMPARE(open.first().at(1).toString(), QString("gros.bin"));
    }

    // ---------------------------------------------------------------- Haze

private:
    const QString HazeGame = QStringLiteral("haze");
    const QString LettroGame = QStringLiteral("lettro");

    // Les données du jour d'un jeu, tirées par son paquet (la grille, le mot…)
    static QJsonObject dayData(Conversation &c, const QString &game, const QDate &day)
    {
        Daily::Board *board = c.daily(game);
        return board ? board->rules().dayData(day).toObject() : QJsonObject();
    }
    static QVector<int> hazeSolution(Conversation &c, const QDate &day)
    {
        QVector<int> out;
        for (const QJsonValue &v : dayData(c, "haze", day).value("solution").toArray())
            out << v.toInt();
        return out;
    }
    // Résultats publiés : « <ms>;<chemin> » (Haze), « <ms>;<essais> » (Lettro)
    static QString hazePayload(const QVector<int> &path, qint64 ms)
    {
        QStringList cells;
        for (int c : path)
            cells << QString::number(c);
        return QString::number(ms) + ';' + cells.join(',');
    }
    static QString lettroPayload(const QStringList &guesses, qint64 ms) { return QString::number(ms) + ';' + guesses.join(','); }

    // Notre résultat Haze du jour (publié ou en attente) : chemin et chrono
    bool hazeResult(Conversation &c, const QDate &day, QVector<int> *path, qint64 *ms)
    {
        QString payload;
        if (!c.dailyResult(HazeGame, day, &payload))
            return false;
        const QStringList parts = payload.split(';');
        if (parts.size() != 2)
            return false;
        *ms = parts[0].toLongLong();
        path->clear();
        for (const QString &cell : parts[1].split(',', Qt::SkipEmptyParts))
            *path << cell.toInt();
        return true;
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
        const QDate today = testDay();
        const QVector<int> solution = hazeSolution(*b.conv, today);

        QVector<int> wrong = solution;
        std::swap(wrong[1], wrong[2]);
        // Publié (le réseau ne juge pas), mais ignoré par chacun
        QVERIFY(b.conv->submitDaily(HazeGame, hazePayload(wrong, 1000)));
        QVERIFY(b.conv->submitDaily(HazeGame, hazePayload(solution, 83000)));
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
        const QDate today = testDay();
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
        const QVector<int> solution = hazeSolution(*b.conv, today);
        b.conv->node().setOffline();
        QVERIFY(!b.conv->submitDaily(HazeGame, hazePayload(solution, 61000)));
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
        const QString game = LettroGame;
        QTRY_VERIFY(b.conv->daily(game) && a.conv->daily(game));
        QVERIFY(b.conv->dailyGames().contains(game));
        const QDate today = testDay();
        const QString word = dayData(*b.conv, game, today).value("word").toString();
        const QString other = word == "ARBRE" ? "TERRE" : "ARBRE";
        QVERIFY(b.conv->submitDaily(game, lettroPayload({other, word}, 30000)));
        QStringList missed; // six essais manqués (QStringList(6, …) : Qt 6 seulement)
        for (int i = 0; i < 6; ++i)
            missed << other;
        QVERIFY(a.conv->submitDaily(game, lettroPayload(missed, 90000)));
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
        const QString game = LettroGame;
        QTRY_VERIFY(b.conv->daily(game));
        const QDate today = testDay();
        const QString word = dayData(*b.conv, game, today).value("word").toString();
        const QString other = word == "ARBRE" ? "TERRE" : "ARBRE";
        // Au clavier, dans la vraie fenêtre (le paquet Lettro dessine et répond)
        auto play = [](ScriptDailyDialog &dialog, const QString &guess) {
            QTest::keyClicks(dialog.view(), guess.toLower());
            QTest::keyClick(dialog.view(), Qt::Key_Return);
        };
        auto guessesOf = [](const ScriptDailyDialog &dialog) {
            QStringList out;
            for (const QJsonValue &g : dialog.state().value("guesses").toArray())
                out << g.toString();
            return out;
        };
        {
            ScriptDailyDialog dialog(*b.conv, game);
            dialog.show();
            QTRY_VERIFY(!dialog.view()->isHidden()); // données du jour prêtes
            QVERIFY(dialog.windowTitle().startsWith("Lettro du "));
            bool rules = false; // règles écrites par le paquet
            for (QLabel *l : dialog.findChildren<QLabel *>())
                rules = rules || l->text().startsWith("Trouvez le mot du jour");
            QVERIFY(rules);
            play(dialog, other);
            play(dialog, other);
            QCOMPARE(guessesOf(dialog).size(), 2);
            // À la souris aussi : une lettre, puis effacée
            QTest::mouseClick(dialog.view(), Qt::LeftButton, {}, dialog.view()->itemCenter("key:Q").toPoint());
            QCOMPARE(dialog.state().value("current").toString(), QString("Q"));
            QTest::mouseClick(dialog.view(), Qt::LeftButton, {}, dialog.view()->itemCenter("back").toPoint());
            QVERIFY(dialog.state().value("current").toString().isEmpty());
        }
        QCOMPARE(b.conv->dailyProgress(game, today), other + ',' + other);
        QVERIFY(b.conv->dailyProgress(game, today.addDays(1)).isEmpty()); // un autre jour : rien
        {
            ScriptDailyDialog dialog(*b.conv, game);
            dialog.show();
            QTRY_VERIFY(!dialog.view()->isHidden());
            QCOMPARE(guessesOf(dialog), QStringList({other, other}));
            play(dialog, word);
            QVERIFY(dialog.state().value("readOnly").toBool()); // finie
            QCOMPARE(dialog.hint(), "Le mot : " + word);         // ended() du paquet
            bool scored = false; // score() du paquet, dans les résultats du jour
            for (QLabel *l : dialog.findChildren<QLabel *>())
                scored = scored || l->text().contains("3/6 · ");
            QVERIFY(scored);
        }
        QVERIFY(b.conv->dailyProgress(game, today).isEmpty());
        QString payload;
        QVERIFY(b.conv->dailyResult(game, today, &payload));
        QCOMPARE(payload.section(';', 1), QStringList({other, other, word}).join(','));

        // Partie d'hier en cours : ignorée aujourd'hui
        b.conv->setDailyProgress(game, today.addDays(-1), other);
        QVERIFY(b.conv->dailyProgress(game, today).isEmpty());
    }

    // ---------------------------------------------------------------- Démineur (jeu tout entier en paquet)

    // A gagne une partie de débutant dans la fenêtre du jeu (clics, drapeau, fenêtre rouverte en cours de partie) :
    // annoncée des deux côtés, classée chez B
    void minesweeperThroughItsWindow()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QVERIFY(Conversation::hostedApps().contains("mines"));
        QVERIFY(a.conv->packageApp("go")); // le go aussi : un paquet comme les autres
        PackageApp *host = a.conv->packageApp("mines");
        QVERIFY(host && host->loaded());
        auto open = [host] {
            auto d = std::make_unique<PackageDialog>(*host, host->package());
            d->setConfirm([](const QString &) { return true; });
            d->show();
            return d;
        };
        auto cell = [](PackageDialog &d, int i) { return d.scene()->itemCenter(QString("c:%1").arg(i)).toPoint(); };
        auto beginner = [](PackageDialog &d) { return d.view().value("games").toObject().value("beginner").toObject(); };
        auto d = open();
        QVERIFY(!cell(*d, 40).isNull());
        QTest::mouseClick(d->scene(), Qt::LeftButton, {}, cell(*d, 40));
        const QString round = beginner(*d).value("round").toString();
        QVERIFY(Apps::createdBy(round, a.onion));
        QCOMPARE(beginner(*d).value("moves").toArray().size(), 1);

        // Les mines de cette partie : les cases où un deuxième clic fait perdre (résultat valable seulement alors)
        Apps::Script s;
        QVERIFY(s.load(host->package().source));
        QSet<int> mines;
        for (int c = 0; c < 81; ++c) {
            const QJsonObject e{{"id", "x"}, {"round", round}, {"kind", "result"}, {"author", a.onion}, {"player", "A"},
                                {"payload", QString("beginner;1000;40.%1").arg(c)}, {"ts", 1}};
            const QJsonArray r = s.call("rebuild", QJsonArray{QJsonValue(QJsonArray{e})})->toObject().value("results").toArray();
            if (!r.isEmpty() && !r[0].toObject().value("won").toBool())
                mines.insert(c);
        }
        QCOMPARE(mines.size(), 10);
        const int mine = *mines.cbegin();
        QTest::mouseClick(d->scene(), Qt::RightButton, {}, cell(*d, mine));
        QCOMPARE(beginner(*d).value("flags").toArray(), QJsonArray({mine}));

        // Fermée, rouverte : la même partie, sur ce poste seulement
        d.reset();
        d = open();
        QCOMPARE(beginner(*d).value("round").toString(), round);
        QCOMPARE(beginner(*d).value("flags").toArray(), QJsonArray({mine}));
        QVERIFY(b.conv->packageApp("mines")->progress().isEmpty());

        for (int c = 0; c < 81; ++c)
            if (!mines.contains(c) && !beginner(*d).value("moves").toArray().contains(c))
                QTest::mouseClick(d->scene(), Qt::LeftButton, {}, cell(*d, c));
        QVERIFY(beginner(*d).value("sent").toBool());
        QTRY_VERIFY(hasSystemLine(*a.conv, "💣 Vous avez déminé une grille débutant en "));
        QTRY_VERIFY(hasSystemLine(*b.conv, "💣 " + a.nick + " a déminé une grille débutant en "));
        const QJsonArray results = b.conv->packageApp("mines")->state().value("results").toArray();
        QCOMPARE(results.size(), 1);
        QVERIFY(results[0].toObject().value("won").toBool());

        // Chez B : le classement du niveau
        auto other = std::make_unique<PackageDialog>(*b.conv->packageApp("mines"), host->package());
        other->show();
        other->input({{"select", "rank:beginner"}});
        QTableWidget *table = nullptr;
        for (QTableWidget *t : other->findChildren<QTableWidget *>())
            if (t->isVisible())
                table = t;
        QVERIFY(table);
        QCOMPARE(table->rowCount(), 1);
        QCOMPARE(table->item(0, 1)->text(), a.nick);
    }

    // Les boîtes de message en texte brut : un pseudo ou un texte de paquet qui ressemble à du HTML s'affiche tel quel
    // (pas de mise en forme, pas de lien ouvert hors de Tor)
    void plainBoxesShowTextAsWritten()
    {
        const QString text = "<a href='https://example.org'>Bob</a> vous propose ceci";
        QString shown;
        Qt::TextFormat format = Qt::AutoText;
        QTimer::singleShot(0, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(box);
            shown = box->text();
            format = box->textFormat();
            box->button(QMessageBox::No)->click();
        });
        QCOMPARE(PlainBox::question(nullptr, "Titre", text), QMessageBox::No);
        QCOMPARE(shown, text);
        QCOMPARE(format, Qt::PlainText);
    }

    // Installer un jeu reçu : son auteur nommé s'il est membre (sa personne, commune à ses postes), averti sinon ; la
    // version remplacée ; la liste des jeux installés et le partage
    void installingAnApp()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QByteArray alice = a.conv->store().personKey();
        QVERIFY(!alice.isEmpty());
        QTRY_COMPARE(b.conv->personName(alice), a.nick);
        QCOMPARE(a.conv->personName(alice), QString("vous"));
        QVERIFY(b.conv->personName(Ed25519::publicKey(Ed25519::generateSeed())).isEmpty());
        QVERIFY(b.conv->personName({}).isEmpty());

        QMap<QString, QByteArray> files = Apps::Package::filesOf(":/apps/cocoban");
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("id", "cocoban-plus");
        files.insert("manifest.json", QJsonDocument(m).toJson());
        const QByteArray archive = Apps::Package::pack(files, a.conv->store().personSeed());
        const Apps::Package p = *Apps::Package::fromArchive(archive);
        QString text = AppInstallDialog::describe(p, b.conv->personName(p.author), std::nullopt);
        QVERIFY2(text.contains("Auteur : " + a.nick + " (signature vérifiée)"), qPrintable(text));
        QVERIFY(text.contains(AppInstallDialog::groupedFingerprint(p.fingerprint)));
        QVERIFY(text.contains("bac à sable"));
        QVERIFY(AppInstallDialog::describe(p, {}, std::nullopt).contains("Auteur : inconnu"));
        Apps::Package older = p;
        older.version = 0;
        older.fingerprint = QString(64, 'a');
        QVERIFY(AppInstallDialog::describe(p, a.nick, older).contains("Remplace la version 0"));
        QVERIFY(AppInstallDialog::describe(p, a.nick, p).contains("déjà installée"));
        // Un nom qui ressemble à des marques de .arg() ne prend pas la place de la version ni de la sorte
        Apps::Package marked = p;
        marked.name = "X %3 %4";
        QVERIFY2(AppInstallDialog::describe(marked, a.nick, std::nullopt).startsWith(p.icon + " X %3 %4, version "
                                                                                     + QString::number(p.version) + " ("),
                 qPrintable(AppInstallDialog::describe(marked, a.nick, std::nullopt)));
        AppInstallDialog same(p, a.nick, p);
        QVERIFY(!same.findChild<QPushButton *>("install")->isEnabled());
        AppInstallDialog fresh(p, a.nick, std::nullopt);
        QVERIFY(fresh.findChild<QPushButton *>("install")->isEnabled());

        // La liste : un jeu par ligne ; « Partager » rend son identifiant
        Apps::Library library(m_dir->filePath("games"));
        QStringList shared;
        InstalledAppsDialog dialog(library, [] {}, [&](const QString &id) { shared << id; });
        QCOMPARE(dialog.list()->count(), 1); // « aucun jeu »
        QVERIFY(!(dialog.list()->item(0)->flags() & Qt::ItemIsSelectable));
        QVERIFY(library.install(archive));
        QCOMPARE(dialog.list()->count(), 1);
        QVERIFY(dialog.list()->item(0)->text().startsWith("Cocoban, version 1"));
        dialog.list()->setCurrentRow(0);
        for (QPushButton *button : dialog.findChildren<QPushButton *>())
            if (button->text() == "Partager dans la conversation")
                button->click();
        QCOMPARE(shared, QStringList({"cocoban-plus"}));
    }

    // Un jeu installé : hébergé dans la conversation, chaque enregistrement cite l'empreinte de sa version ; ceux d'une
    // autre version sont écartés (comptés), jamais mêlés ; désinstallé, il disparaît
    void installedAppCitesItsVersion()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        auto version = [&](int v) {
            QMap<QString, QByteArray> files = Apps::Package::filesOf(":/apps/mines");
            QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
            m.insert("id", "mines-plus");
            m.insert("version", v);
            files.insert("manifest.json", QJsonDocument(m).toJson());
            return *Apps::Package::fromArchive(Apps::Package::pack(files, a.conv->store().personSeed()));
        };
        const Apps::Package v1 = version(1), v2 = version(2);
        QVERIFY(v1.fingerprint != v2.fingerprint);
        QVERIFY(!a.conv->packageApp("mines-plus"));
        a.conv->setInstalledApps({v1});
        b.conv->setInstalledApps({v1});
        PackageApp *host = a.conv->packageApp("mines-plus");
        QVERIFY(host && host->loaded());
        QVERIFY(host->notice().isEmpty());

        // Une partie perdue au deuxième clic : publiée, l'empreinte devant son contenu
        const QString round = host->context().value("round").toString();
        QString published;
        for (int c = 0; c < 81 && published.isEmpty(); ++c)
            if (c != 40)
                published = host->act({{"type", "result"}, {"level", "beginner"}, {"round", round}, {"ms", 1000},
                                       {"moves", QJsonArray{40, c}}});
        QCOMPARE(published, round);
        const QList<QJsonObject> records = a.conv->node().gameRecords("mines-plus");
        QCOMPARE(records.size(), 1);
        QVERIFY(Apps::payload(records[0]).startsWith(v1.fingerprint.left(16) + ":beginner;1000;"));
        QTRY_COMPARE(b.conv->packageApp("mines-plus")->state().value("results").toArray().size(), 1);
        QCOMPARE(b.conv->packageApp("mines-plus")->state().value("results").toArray()[0].toObject().value("round").toString(),
                 round);

        // Une autre version chez B : la partie n'y est plus, comptée à part
        b.conv->setInstalledApps({v2});
        PackageApp *other = b.conv->packageApp("mines-plus");
        QCOMPARE(other->package().version, 2);
        QVERIFY(other->state().value("results").toArray().isEmpty());
        QCOMPARE(other->otherVersions(), 1);
        QCOMPARE(other->context().value("otherVersions").toInt(), 1);
        QCOMPARE(other->notice(), QString("Une manche d'une autre version de cette app ne s'affiche pas ici."));
        {
            PackageDialog d(*other, other->package());
            QVERIFY(!d.findChild<QLabel *>("notice")->text().isEmpty());
        }
        b.conv->setInstalledApps({v1}); // de retour : la table est restée
        QCOMPARE(b.conv->packageApp("mines-plus")->state().value("results").toArray().size(), 1);

        // Désinstallé ; les jeux intégrés restent, sans empreinte
        b.conv->setInstalledApps({});
        QVERIFY(!b.conv->packageApp("mines-plus"));
        QVERIFY(b.conv->packageApp("mines"));
        Apps::Package unknown = v1;
        unknown.kind = "weekly";
        QVERIFY(!Apps::Package::isKnownKind(unknown.kind));
        b.conv->setInstalledApps({unknown});
        QVERIFY(!b.conv->packageApp("mines-plus")); // pas une sorte qu'il connaît
    }

    // Un jeu du jour installé : servi comme un intégré (tableau, fenêtre, annonces), son empreinte dans chaque
    // résultat ; une autre version ne voit pas ses résultats ; désinstallé, il disparaît
    void installedDailyGame()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        auto version = [&](int v) {
            QMap<QString, QByteArray> files = Apps::Package::filesOf(":/apps/lettro");
            QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
            m.insert("id", "lettro-bis");
            m.insert("name", "Lettro bis");
            m.insert("version", v);
            files.insert("manifest.json", QJsonDocument(m).toJson());
            return *Apps::Package::fromArchive(Apps::Package::pack(files, a.conv->store().personSeed()));
        };
        const Apps::Package v1 = version(1), v2 = version(2);
        QVERIFY(Apps::Package::isKnownKind(v1.kind));
        QVERIFY(!b.conv->dailyGames().contains("lettro-bis"));
        a.conv->setInstalledApps({v1});
        b.conv->setInstalledApps({v1});
        QCOMPARE(b.conv->dailyGames().last(), QString("lettro-bis"));
        QTRY_VERIFY(a.conv->daily("lettro-bis") && b.conv->daily("lettro-bis"));
        QCOMPARE(b.conv->dailyPackage("lettro-bis")->fingerprint, v1.fingerprint);

        const QDate today = testDay();
        const QString word = dayData(*a.conv, "lettro-bis", today).value("word").toString();
        QCOMPARE(word, dayData(*a.conv, LettroGame, today).value("word").toString()); // mêmes règles que Lettro
        QVERIFY(a.conv->submitDaily("lettro-bis", lettroPayload({word}, 20000)));
        const QList<QJsonObject> records = a.conv->node().gameRecords("lettro-bis");
        QCOMPARE(records.size(), 1);
        QCOMPARE(Apps::payload(records[0]), v1.fingerprint.left(16) + ":20000;" + word);
        QString mine;
        QVERIFY(a.conv->dailyResult("lettro-bis", today, &mine));
        QCOMPARE(mine, "20000;" + word); // sans l'empreinte, pour le paquet
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " a trouvé le Lettro du jour en 1 essai"));
        QTRY_COMPARE(b.conv->daily("lettro-bis")->results(today, b.conv->dailyPlayerOf()).size(), 1);
        QVERIFY(b.conv->daily(LettroGame)->results(today, b.conv->dailyPlayerOf()).isEmpty());
        {
            ScriptDailyDialog dialog(*b.conv, "lettro-bis");
            QVERIFY(dialog.windowTitle().startsWith("Lettro bis du "));
        }

        // Une autre version chez B : le résultat de A n'y compte pas
        b.conv->setInstalledApps({v2});
        QCOMPARE(b.conv->dailyPackage("lettro-bis")->version, 2);
        QVERIFY(b.conv->daily("lettro-bis")->results(today, b.conv->dailyPlayerOf()).isEmpty());
        b.conv->setInstalledApps({v1});
        QCOMPARE(b.conv->daily("lettro-bis")->results(today, b.conv->dailyPlayerOf()).size(), 1);

        b.conv->setInstalledApps({});
        QVERIFY(!b.conv->daily("lettro-bis"));
        QVERIFY(!b.conv->dailyGames().contains("lettro-bis"));
        QVERIFY(b.conv->daily(LettroGame));
    }

private:
    // Lettro sous un autre identifiant, une fonction remplacée par la sienne
    Apps::Package lettroWith(const QString &id, const QString &patch)
    {
        QMap<QString, QByteArray> files = Apps::Package::filesOf(":/apps/lettro");
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("id", id);
        m.insert("name", id);
        files.insert("manifest.json", QJsonDocument(m).toJson());
        files["app.js"] += "\n" + patch.toUtf8() + "\n";
        return *Apps::Package::fromArchive(Apps::Package::pack(files, person('a').conv->store().personSeed()));
    }

private slots:

    // La table d'un jeu ne change pas avec les enregistrements d'un autre ; elle suit les siens, l'historique effacé
    // compris
    void tablesFollowOnlyTheirGame()
    {
        pair();
        Person &a = person('a');
        Apps::Table x(a.conv->node(), a.conv->store(), "jeu-x"), y(a.conv->node(), a.conv->store(), "jeu-y");
        QVERIFY(x.events().isEmpty() && y.events().isEmpty());
        const quint64 before = y.revision();
        for (int i = 0; i < 3; ++i) {
            QVERIFY(x.publish("r", "coup", QString::number(i)));
            QCOMPARE(x.events().size(), i + 1); // lue entre deux : prolongée
        }
        QCOMPARE(y.revision(), before);
        QCOMPARE(x.events().last().payload, QString("2"));
        QCOMPARE(x.events().first().player, x.me());
        a.conv->node().clearHistory();
        QVERIFY(x.events().isEmpty());
        QVERIFY(x.publish("r", "coup", "après"));
        QCOMPARE(x.events().size(), 1);
        QCOMPARE(x.events().first().payload, QString("après"));
    }

    // Des enregistrements arrivés d'un coup (chargement, rattrapage) : un seul changed par app, un seul dailyChanged
    // par jeu du jour, au tour suivant de la boucle
    void burstsAreNotifiedOnce()
    {
        pair();
        Person &a = person('a');
        QMap<QString, QByteArray> files = Apps::Package::filesOf(":/apps/mines");
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("id", "mines-plus");
        files.insert("manifest.json", QJsonDocument(m).toJson());
        a.conv->setInstalledApps({*Apps::Package::fromArchive(Apps::Package::pack(files, a.conv->store().personSeed()))});
        PackageApp *host = a.conv->packageApp("mines-plus");
        QVERIFY(host);
        QTRY_VERIFY(a.conv->daily(LettroGame));
        QTest::qWait(50);
        QSignalSpy changed(host, &PackageHost::changed);
        QSignalSpy daily(a.conv.get(), &Conversation::dailyChanged);
        Apps::Table table(a.conv->node(), a.conv->store(), "mines-plus");
        for (int i = 0; i < 20; ++i)
            QVERIFY(table.publish("r" + QString::number(i), "result", "0000000000000000:autre version"));
        const QDate today = testDay();
        const QString word = dayData(*a.conv, LettroGame, today).value("word").toString();
        for (int i = 0; i < 20; ++i)
            QVERIFY(a.conv->submitDaily(LettroGame, lettroPayload({word}, 20000 + i)));
        QCOMPARE(changed.count(), 0);
        QTRY_COMPARE(changed.count(), 1);
        QTRY_VERIFY(hasSystemLine(*a.conv, "Vous avez trouvé le Lettro du jour en 1 essai"));
        QTest::qWait(50);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(host->otherVersions(), 20);
        int lettro = 0;
        for (const QList<QVariant> &args : daily)
            lettro += args.value(0).toString() == LettroGame;
        QCOMPARE(lettro, 1);
        QCOMPARE(a.conv->daily(LettroGame)->results(today, a.conv->dailyPlayerOf()).size(), 1); // le meilleur
    }

    // Le menu 🧩 : jeux du jour intégrés, apps intégrées, puis installées ; ✔ devant un jeu du jour joué aujourd'hui,
    // une fois ses données prêtes
    void appsMenuModel()
    {
        pair();
        Person &a = person('a');
        QTRY_VERIFY(a.conv->daily(LettroGame));
        a.conv->setInstalledApps({lettroWith("lettro-bis", "")});
        const QList<Conversation::AppEntry> before = a.conv->apps();
        QStringList ids;
        QList<int> sections;
        for (const Conversation::AppEntry &e : before) {
            ids << e.id;
            sections << e.section;
        }
        QVERIFY(std::is_sorted(sections.cbegin(), sections.cend()));
        QCOMPARE(ids.last(), QString("lettro-bis"));
        QCOMPARE(before.last().section, Conversation::AppEntry::Installed);
        QVERIFY(before.last().daily && !before.last().played);
        QVERIFY(ids.contains("go") && ids.contains(LettroGame));
        for (const Conversation::AppEntry &e : before)
            if (e.id == LettroGame)
                QCOMPARE(e.section, Conversation::AppEntry::BuiltInDaily);

        const QDate today = testDay();
        QTRY_VERIFY(a.conv->daily("lettro-bis"));
        const QString word = dayData(*a.conv, "lettro-bis", today).value("word").toString();
        QVERIFY(a.conv->submitDaily("lettro-bis", lettroPayload({word}, 20000)));
        a.conv->prepareDaily("lettro-bis");
        QTRY_VERIFY(a.conv->dailyReady("lettro-bis"));
        const Conversation::AppEntry after = a.conv->apps().last();
        QVERIFY(after.played);
        QVERIFY2(after.text.startsWith("✔ lettro-bis"), qPrintable(after.text));
        for (const Conversation::AppEntry &e : a.conv->apps())
            if (e.id == LettroGame)
                QVERIFY(!e.played);

        // Le texte écrit par le paquet (menu) ; un paquet qui ne se charge pas reste dans le menu, mais ne démarre
        // pas (MainWindow::openPackage le dit)
        const Apps::Package told = minesVariant("mines-told", 1, "app.menu = function (state, ctx) { return "
                                                                  "'Démineur : 2 parties vous attendent'; };").second;
        const Apps::Package broken = minesVariant("mines-broken", 1, "}{").second;
        a.conv->setInstalledApps({told, broken});
        QHash<QString, Conversation::AppEntry> byId;
        for (const Conversation::AppEntry &e : a.conv->apps())
            byId.insert(e.id, e);
        QCOMPARE(byId.value("mines-told").text, QString("Démineur : 2 parties vous attendent"));
        QVERIFY(byId.value("mines-told").icon == told.icon && !byId.value("mines-told").daily);
        QVERIFY(byId.contains("mines-broken"));
        QVERIFY(byId.value("mines-broken").text.startsWith("mines-broken, "));
        QVERIFY(a.conv->packageApp("mines-told")->loaded());
        QVERIFY(!a.conv->packageApp("mines-broken")->loaded());
        QVERIFY(!byId.contains("lettro-bis")); // désinstallé
    }

    // Partie finie, mais result en erreur ou qui ne compte pas : rien n'est publié, la partie reste en cours (sans
    // l'essai qui l'a finie) ; elle n'est pas perdue pour la journée
    void dailyResultInErrorIsNotPublished()
    {
        pair();
        Person &b = person('b');
        QTRY_VERIFY(b.conv->daily(LettroGame)); // tableau prêt (le groupe connu) : sinon, pas de mot du jour
        const QDate today = testDay();
        const QString word = dayData(*b.conv, LettroGame, today).value("word").toString();
        const QString other = word == "ARBRE" ? "TERRE" : "ARBRE";
        const QMap<QString, QString> broken{{"lettro-throws", "app.result = function () { throw new Error('cassé'); };"},
                                            {"lettro-junk", "app.result = function () { return 'n importe quoi'; };"}};
        for (auto it = broken.cbegin(); it != broken.cend(); ++it) {
            const QString game = it.key();
            b.conv->setInstalledApps({lettroWith(game, it.value())});
            QTRY_VERIFY(b.conv->daily(game));
            {
                ScriptDailyDialog dialog(*b.conv, game);
                dialog.show();
                QTRY_VERIFY(!dialog.view()->isHidden());
                for (const QString &guess : {other, word}) {
                    QTest::keyClicks(dialog.view(), guess.toLower());
                    QTest::keyClick(dialog.view(), Qt::Key_Return);
                }
                // Finie pour le paquet (sinon : le jeu, son message et l'état, pour comprendre)
                QVERIFY2(dialog.state().value("readOnly").toBool(),
                         qPrintable(QStringLiteral("%1, mot %2 : « %3 » %4")
                                        .arg(game, word, dialog.hint(),
                                             QString::fromUtf8(QJsonDocument(dialog.state()).toJson(QJsonDocument::Compact)))));
                bool told = false;
                for (QLabel *l : dialog.findChildren<QLabel *>())
                    told = told || l->text().startsWith("Résultat non publié");
                QVERIFY2(told, qPrintable(game));
                if (game == "lettro-throws")
                    QVERIFY2(dialog.hint().contains("cassé"), qPrintable(dialog.hint()));
            }
            QVERIFY2(b.conv->node().gameRecords(game).isEmpty(), qPrintable(game));
            QVERIFY(!b.conv->dailyPending(game));
            QString payload;
            QVERIFY(!b.conv->dailyResult(game, today, &payload));
            QCOMPARE(b.conv->dailyProgress(game, today), other); // à reprendre
        }
    }

    // Sur plusieurs jours (horloge de test) : la série compte chaque jour réussi ; un résultat resté en attente du
    // réseau est publié le lendemain pour son jour, et le nouveau jour est une nouvelle partie
    void dailyOverSeveralDays()
    {
        pair();
        startDaysAgo(4);
        Person &a = person('a'), &b = person('b');
        QTRY_VERIFY(a.conv->daily(LettroGame) && b.conv->daily(LettroGame));
        auto solve = [this](Person &who) {
            const QString word = dayData(*who.conv, LettroGame, testDay()).value("word").toString();
            return who.conv->submitDaily(LettroGame, lettroPayload({word}, 20000));
        };
        auto streak = [this](Person &who, const QDate &day) {
            return who.conv->daily(LettroGame)->streak(day, 2, who.conv->dailyPlayerOf());
        };
        const QDate first = testDay();
        QVERIFY(solve(a));
        QTRY_COMPARE(streak(b, first), 1);

        passToNextDay();
        const QDate second = testDay();
        QCOMPARE(second, first.addDays(1));
        QString payload;
        QVERIFY(!b.conv->dailyResult(LettroGame, second, &payload)); // une nouvelle partie
        QVERIFY(solve(b));
        QTRY_COMPARE(streak(a, second), 2);

        // B finit le troisième jour hors réseau ; le réseau revient le lendemain : publié pour son jour, daté de la fin
        // de la partie (A ne le recevrait pas par la synchronisation : B est arrivé dans la conversation aujourd'hui,
        // cf. History::cutoffFor)
        passToNextDay();
        const QDate third = testDay();
        b.conv->node().setOffline();
        QVERIFY(!solve(b));
        QVERIFY(b.conv->dailyPending(LettroGame));
        passToNextDay();
        b.conv->node().setOnline(b.onion);
        QTRY_VERIFY(!b.conv->dailyPending(LettroGame));
        QList<QJsonObject> published;
        for (const QJsonObject &r : b.conv->node().gameRecords(LettroGame))
            if (Apps::round(r) == Daily::roundOf(third))
                published << r;
        QCOMPARE(published.size(), 1);
        QCOMPARE(Daily::todayUtc(Protocol::Message::timestamp(published.first())), third);
        QCOMPARE(b.conv->daily(LettroGame)->results(third, b.conv->dailyPlayerOf()).size(), 1);
        QVERIFY(b.conv->daily(LettroGame)->results(testDay(), b.conv->dailyPlayerOf()).isEmpty());
        QCOMPARE(b.conv->daily(LettroGame)->streak(third, 2, b.conv->dailyPlayerOf()), 3);
        QVERIFY(b.conv->dailyResult(LettroGame, third, &payload));
        QVERIFY(!b.conv->dailyResult(LettroGame, testDay(), &payload)); // le quatrième jour : une nouvelle partie
    }

    // Historique effacé : les résultats du jour qu'il contenait ne comptent plus, ni chez nous ni pour la série
    void dailyBoardFollowsClearedHistory()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QTRY_VERIFY(a.conv->daily(LettroGame) && b.conv->daily(LettroGame));
        const QDate today = testDay();
        const QString word = dayData(*b.conv, LettroGame, today).value("word").toString();
        QVERIFY(b.conv->submitDaily(LettroGame, lettroPayload({word}, 20000)));
        QTRY_COMPARE(a.conv->daily(LettroGame)->results(today, a.conv->dailyPlayerOf()).size(), 1);
        QString payload;
        QVERIFY(b.conv->dailyResult(LettroGame, today, &payload));

        QSignalSpy changed(a.conv.get(), &Conversation::dailyChanged);
        a.conv->node().clearHistory();
        QVERIFY(changed.count() >= 1);
        QVERIFY(a.conv->daily(LettroGame)->results(today, a.conv->dailyPlayerOf()).isEmpty());
        QCOMPARE(a.conv->daily(LettroGame)->streak(today, 2, a.conv->dailyPlayerOf()), 0);
        b.conv->node().clearHistory();
        QVERIFY(!b.conv->dailyResult(LettroGame, today, &payload));
    }

    // Données du jour trop longues à calculer : désinstaller le jeu (ou fermer la conversation) n'attend pas la fin
    // du budget (20 s), le calcul est interrompu
    void slowDayDataIsStoppedAtOnce()
    {
        pair();
        Person &b = person('b');
        const Apps::Package slow = lettroWith("lettro-slow", "app.day = function () { for (;;) {} };");
        QTRY_VERIFY(b.conv->daily(LettroGame));
        b.conv->setInstalledApps({slow});
        b.conv->prepareDaily("lettro-slow");
        QTest::qWait(300); // dans sa boucle
        QVERIFY(!b.conv->dailyReady("lettro-slow"));
        QElapsedTimer timer;
        timer.start();
        b.conv->setInstalledApps({});
        QVERIFY2(timer.elapsed() < 3000, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(!b.conv->daily("lettro-slow"));

        // De même à la fermeture
        b.conv->setInstalledApps({slow});
        b.conv->prepareDaily("lettro-slow");
        QTest::qWait(300);
        timer.restart();
        b.conv.reset();
        QVERIFY2(timer.elapsed() < 3000, qPrintable(QString::number(timer.elapsed())));
    }

    // Un jeu du jour qui ne se charge pas, ou dont day échoue : sa fenêtre le dit au lieu d'attendre pour toujours
    void dailyErrorsAreShown()
    {
        pair();
        Person &b = person('b');
        QTRY_VERIFY(b.conv->daily(LettroGame));
        b.conv->setInstalledApps({lettroWith("lettro-noday", "app.day = function () { throw new Error('pas de mot'); };"),
                                  lettroWith("lettro-syntax", "}{")});
        auto told = [](QDialog &dialog, const QString &part) {
            for (QLabel *l : dialog.findChildren<QLabel *>())
                if (l->isVisibleTo(&dialog) && l->text().contains(part))
                    return true;
            return false;
        };
        {
            QTRY_VERIFY(b.conv->daily("lettro-noday"));
            ScriptDailyDialog dialog(*b.conv, "lettro-noday");
            dialog.show();
            QTRY_VERIFY(told(dialog, "ne peut pas préparer la partie du jour"));
            QVERIFY(told(dialog, "pas de mot"));
            QVERIFY(dialog.view()->isHidden());
        }
        {
            QTRY_VERIFY(b.conv->daily("lettro-syntax"));
            ScriptDailyDialog dialog(*b.conv, "lettro-syntax");
            dialog.show();
            QVERIFY(told(dialog, "L'app ne peut pas démarrer"));
            QTRY_VERIFY(told(dialog, "ne peut pas préparer la partie du jour"));
        }
    }

    // Un jeu du jour installé désinstallé pendant que sa fenêtre est ouverte : la fenêtre le dit et s'arrête, le chrono
    // et la fin de partie ne touchent plus à rien (sans cela : table introuvable, arrêt du programme)
    void dailyDialogSurvivesUninstall()
    {
        pair();
        Person &b = person('b');
        QTRY_VERIFY(b.conv->daily(LettroGame)); // tableau prêt (le groupe connu) : sinon, pas de mot du jour
        const QDate today = testDay();
        const QString word = dayData(*b.conv, LettroGame, today).value("word").toString();
        b.conv->setInstalledApps({lettroWith("lettro-bis", {})});
        QTRY_VERIFY(b.conv->daily("lettro-bis"));
        ScriptDailyDialog dialog(*b.conv, "lettro-bis");
        dialog.show();
        QTRY_VERIFY(!dialog.view()->isHidden());
        QTest::keyClicks(dialog.view(), word.left(2).toLower());

        b.conv->setInstalledApps({});
        QVERIFY(!b.conv->daily("lettro-bis"));
        bool told = false;
        for (QLabel *l : dialog.findChildren<QLabel *>())
            told = told || l->text().contains("plus installée");
        QVERIFY(told);
        QTest::qWait(300); // un tour du chrono (250 ms)
        QTest::keyClicks(dialog.view(), word.mid(2).toLower());
        QTest::keyClick(dialog.view(), Qt::Key_Return);
        QVERIFY(b.conv->node().gameRecords("lettro-bis").isEmpty());
        QVERIFY(!b.conv->dailyPending("lettro-bis"));
        QString payload;
        QVERIFY(!b.conv->dailyResult("lettro-bis", today, &payload));
        QVERIFY(!b.conv->submitDaily("lettro-bis", "x"));
        QCOMPARE(b.conv->dailyStartedAt("lettro-bis", today), 0);
    }

    // A et C ont l'app et s'en sont servis ici ; B la demande : A répond le premier, C voit son offre (le même
    // fichier) et se tait. Une seule offre en tout
    void onlyOneMemberAnswers()
    {
        trio();
        Person &a = person('a'), &b = person('b'), &c = person('c');
        const auto [archive, p] = minesVariant("mines-plus");
        QTemporaryDir dir;
        const QString path = dir.filePath("mines-plus.p2papp");
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(archive);
        }
        int asked = 0; // C : sa réponse prévue a eu lieu (elle commence par chercher le fichier)
        for (Person *x : {&a, &c}) {
            x->conv->setInstalledApps({p});
            x->conv->appSharing().setFileSource([&path, &asked, x, &c](const QString &app) {
                asked += x == &c;
                return app == "mines-plus" ? AppSharing::File{path, "💣 mines-plus"} : AppSharing::File{};
            });
            Apps::Table t(x->conv->node(), x->conv->store(), "mines-plus");
            QVERIFY(t.publish("r-" + x->onion.left(1), "result", p.versionTag() + ":x")); // servie ici
        }
        a.conv->appSharing().setAnswerDelay(0, 0);
        c.conv->appSharing().setAnswerDelay(400, 400);
        QTRY_COMPARE(b.conv->node().gameRecords("mines-plus").size(), 2);
        QTRY_COMPARE(c.conv->node().gameRecords("mines-plus").size(), 2);

        auto offers = [](Person &x) {
            int n = 0;
            for (const QJsonObject &r : x.conv->node().gameRecords("apps"))
                n += Apps::kind(r) == "offer";
            return n;
        };
        QVERIFY(b.conv->appSharing().request("mines-plus", p.versionTag()));
        QTRY_COMPARE(offers(c), 1);
        QTRY_COMPARE(asked, 1); // C a fini d'attendre, et s'est tu
        QCoreApplication::processEvents();
        for (Person *x : {&a, &b, &c})
            QCOMPARE(offers(*x), 1);
        QTRY_COMPARE(b.conv->appSharing().offeredArchive("mines-plus", p.versionTag()), archive);
    }

    // Le bandeau de B pour une app qui lui manque : à demander, demandée, offerte (fichier pas encore là), arrivée
    // (vérifiée, avec son nom) ; ignorée : caché. Un rattrapage d'enregistrements ne donne qu'un changed
    void appBarStates()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const auto [archive, p] = minesVariant("mines-plus");
        QTemporaryDir dir;
        const QString path = dir.filePath("mines-plus.p2papp");
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(archive);
        }
        AppSharing &sharing = b.conv->appSharing();
        QCOMPARE(sharing.bar().state, AppSharing::Bar::Hidden);
        a.conv->setInstalledApps({p});
        a.conv->appSharing().setAnswerDelay(0, 0);
        Apps::Table t(a.conv->node(), a.conv->store(), "mines-plus");
        QSignalSpy changed(&sharing, &AppSharing::changed);
        for (int i = 0; i < 20; ++i)
            QVERIFY(t.publish(QString("r%1").arg(i), "move", p.recordPrefix() + "x"));
        QTRY_COMPARE(b.conv->node().gameRecords("mines-plus").size(), 20);
        QTRY_VERIFY(changed.count() >= 1);
        QVERIFY2(changed.count() < 20, qPrintable(QString::number(changed.count())));

        AppSharing::Bar bar = sharing.bar();
        QCOMPARE(bar.state, AppSharing::Bar::Ask);
        QCOMPARE(bar.app, QString("mines-plus"));
        QCOMPARE(bar.version, p.versionTag());
        QCOMPARE(bar.players, QStringList({a.conv->node().ownPlayer()}));
        QVERIFY(bar.name.isEmpty()); // pas encore vérifiée : le bandeau cite l'identifiant

        // Demandée : A n'a pas (encore) de fichier à joindre
        QVERIFY(sharing.request(bar.app, bar.version));
        QCOMPARE(sharing.bar().state, AppSharing::Bar::Requested);

        // Une offre dont le fichier n'est pas là : en route
        QVERIFY(sharing.offer(bar.app, bar.version, QString(64, 'e')));
        QCOMPARE(sharing.bar().state, AppSharing::Bar::Arriving);
        QVERIFY(sharing.bar().name.isEmpty());

        // A répond : le fichier arrive, vérifié ; son nom vient du paquet
        a.conv->appSharing().setFileSource([&path](const QString &app) {
            return app == "mines-plus" ? AppSharing::File{path, "💣 mines-plus"} : AppSharing::File{};
        });
        QVERIFY(sharing.request(bar.app, bar.version));
        QTRY_COMPARE(sharing.bar().state, AppSharing::Bar::Ready);
        QCOMPARE(sharing.bar().name, p.icon + " mines-plus");
        QCOMPARE(sharing.offeredArchive(bar.app, bar.version), archive);

        // Ignorée : plus de bandeau
        sharing.dismiss(bar.app, bar.version);
        QCOMPARE(sharing.bar().state, AppSharing::Bar::Hidden);
    }

    // Ce qui manque à B : par app, la version la plus récemment utilisée (quel que soit l'ordre d'arrivée), et qui
    // s'en sert ; les apps les plus récentes d'abord ; une version ignorée laisse voir la précédente
    void missingKeepsTheNewestVersion()
    {
        trio();
        Person &a = person('a'), &b = person('b'), &c = person('c');
        const QString v1 = minesVariant("x-one", 1).second.versionTag(), v2 = minesVariant("x-one", 2).second.versionTag();
        const QString y = minesVariant("y-two").second.versionTag();
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        auto use = [now](Person &who, const QString &app, const QString &version, qint64 ago) {
            Apps::Table t(who.conv->node(), who.conv->store(), app);
            return t.publish(QString("r%1").arg(ago), "move", version + ":x", now - ago);
        };
        QVERIFY(use(c, "x-one", v1, 60000));
        QVERIFY(use(a, "x-one", v2, 30000));
        QVERIFY(use(c, "x-one", v1, 40000)); // arrivée après, mais plus ancienne
        QVERIFY(use(a, "y-two", y, 10000));
        QTRY_COMPARE(b.conv->node().gameRecords().size(), 4);

        QList<AppSharing::Missing> m = b.conv->appSharing().missing();
        QCOMPARE(m.size(), 2);
        QCOMPARE(m[0].app, QString("y-two"));
        QCOMPARE(m[1].app, QString("x-one"));
        QCOMPARE(m[1].version, v2);
        QCOMPARE(m[1].players, QStringList({a.conv->node().ownPlayer()}));
        QVERIFY(!m[1].requested && m[1].fileId.isEmpty());

        // C s'en sert de nouveau, plus récemment : sa version passe devant, et l'app aussi
        QVERIFY(use(c, "x-one", v1, 5000));
        QTRY_COMPARE(b.conv->node().gameRecords().size(), 5);
        m = b.conv->appSharing().missing();
        QCOMPARE(m[0].app, QString("x-one"));
        QCOMPARE(m[0].version, v1);
        QCOMPARE(m[0].players, QStringList({c.conv->node().ownPlayer()}));

        // Ignorée : la version précédente revient ; ignorée aussi : plus rien pour cette app
        b.conv->appSharing().dismiss("x-one", v1);
        m = b.conv->appSharing().missing();
        QCOMPARE(m.size(), 2);
        QCOMPARE(m[1].version, v2);
        b.conv->appSharing().dismiss("x-one", v2);
        m = b.conv->appSharing().missing();
        QCOMPARE(m.size(), 1);
        QCOMPARE(m[0].app, QString("y-two"));
        // Celles qu'on utilise soi-même ne manquent pas
        QVERIFY(a.conv->appSharing().missing().size() == 1 && a.conv->appSharing().missing()[0].app == "x-one");
    }

    // Une app que B n'a pas : A l'utilise, B la voit, la demande ; A répond tout seul (son fichier joint, puis l'offre
    // qui le cite), une seule fois, pas avant de s'en être servi ici, et malgré une offre fausse ; B la reçoit et
    // l'installe. Une offre d'un fichier trop gros ou d'un autre paquet ne compte pas. Ignorée : plus proposée.
    // « apps » est réservé
    // Un membre re-signe le jeu d'un autre (même contenu, sa signature) : l'installation le signale, de quelque côté
    // qu'on la fasse ; un autre jeu, ou le même signé par une seule personne, rien
    void resignedPackageIsFlagged()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QMap<QString, QByteArray> files = Apps::Package::filesOf(":/apps/mines");
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("id", "mines-copie");
        files.insert("manifest.json", QJsonDocument(m).toJson());
        const QByteArray original = Apps::Package::pack(files, a.conv->store().personSeed());
        const QByteArray copy = Apps::Package::pack(files, b.conv->store().personSeed());
        const Apps::Package byA = *Apps::Package::fromArchive(original), byB = *Apps::Package::fromArchive(copy);
        QCOMPARE(byA.fingerprint, byB.fingerprint);
        QVERIFY(byA.author != byB.author);

        QTemporaryDir dir;
        auto share = [&dir](Person &p, const QByteArray &archive, const QString &name) {
            const QString path = dir.filePath(name);
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly) || f.write(archive) != archive.size())
                return false;
            f.close();
            const QString id = QString::fromLatin1(QCryptographicHash::hash(archive, QCryptographicHash::Sha256).toHex());
            return !p.conv->node().sendFile(path).isEmpty() && p.conv->appSharing().offer("mines-copie", Apps::Package::fromArchive(archive)->versionTag(), id);
        };
        QVERIFY(share(a, original, "a.p2papp"));
        QVERIFY(b.conv->appSharing().otherAuthors(byA).isEmpty()); // la copie n'est pas encore là
        QVERIFY(share(b, copy, "b.p2papp"));
        const QString originalId =
            QString::fromLatin1(QCryptographicHash::hash(original, QCryptographicHash::Sha256).toHex());
        const QString copyId = QString::fromLatin1(QCryptographicHash::hash(copy, QCryptographicHash::Sha256).toHex());
        QTRY_VERIFY(a.conv->node().files().has(copyId));
        QTRY_VERIFY(b.conv->node().files().has(originalId));
        QTRY_COMPARE(a.conv->node().gameRecords("apps").size(), 2);
        QTRY_COMPARE(b.conv->node().gameRecords("apps").size(), 2);

        QCOMPARE(a.conv->appSharing().otherAuthors(byB), QList<QByteArray>{byA.author});
        QCOMPARE(a.conv->appSharing().otherAuthors(byA), QList<QByteArray>{byB.author});
        QCOMPARE(b.conv->appSharing().otherAuthors(byB), QList<QByteArray>{byA.author});
        const QString text = AppInstallDialog::describe(byB, b.nick, std::nullopt, {a.nick});
        QVERIFY2(text.contains("la même application a aussi été partagée sous la signature de " + a.nick), qPrintable(text));
        QVERIFY(!AppInstallDialog::describe(byB, b.nick, std::nullopt).contains("Attention"));

        // Un autre jeu (autre contenu) : rien
        const Apps::Package other = minesVariant("mines-copie", 2).second;
        QVERIFY(a.conv->appSharing().otherAuthors(other).isEmpty());
    }

    void missingAppIsRequestedAndOffered()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QMap<QString, QByteArray> files = Apps::Package::filesOf(":/apps/mines");
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("id", "mines-plus");
        m.insert("name", "Démineur plus");
        files.insert("manifest.json", QJsonDocument(m).toJson());
        const QByteArray archive = Apps::Package::pack(files, a.conv->store().personSeed());
        const Apps::Package p = *Apps::Package::fromArchive(archive);
        QTemporaryDir dir;
        const QString path = dir.filePath("mines-plus.p2papp");
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(archive);
        }
        a.conv->setInstalledApps({p});
        a.conv->appSharing().setAnswerDelay(0, 0);
        a.conv->appSharing().setFileSource([&path](const QString &app) {
            return app == "mines-plus" ? AppSharing::File{path, "💣 Démineur plus"} : AppSharing::File{};
        });
        QVERIFY(b.conv->appSharing().missing().isEmpty());
        const QString version = p.versionTag();
        const QString fileId = QString::fromLatin1(QCryptographicHash::hash(archive, QCryptographicHash::Sha256).toHex());
        auto offers = [&a](const QString &file) {
            int n = 0;
            for (const QJsonObject &r : a.conv->node().gameRecords("apps"))
                n += Apps::kind(r) == "offer" && Apps::payload(r).endsWith(file);
            return n;
        };
        // Les demandes arrivées chez A, puis ses minuteurs à délai nul passés (sa réponse serait partie)
        auto requestsAtA = [&a] {
            int n = 0;
            for (const QJsonObject &r : a.conv->node().gameRecords("apps"))
                n += Apps::kind(r) == "request";
            return n;
        };
        auto settle = [] {
            for (int i = 0; i < 5; ++i)
                QCoreApplication::processEvents();
        };

        // Demandée avant que A s'en serve dans la conversation : il ne dit pas qu'il l'a
        QVERIFY(b.conv->appSharing().request("mines-plus", version));
        QTRY_COMPARE(requestsAtA(), 1);
        settle();
        QCOMPARE(offers(fileId), 0);

        // A joue une partie : B voit l'app qui lui manque, et qui l'utilise
        PackageApp *host = a.conv->packageApp("mines-plus");
        const QString round = host->context().value("round").toString();
        QString published;
        for (int c = 0; c < 81 && published.isEmpty(); ++c)
            if (c != 40)
                published = host->act({{"type", "result"}, {"level", "beginner"}, {"round", round}, {"ms", 1000},
                                       {"moves", QJsonArray{40, c}}});
        QCOMPARE(published, round);
        QTRY_COMPARE(b.conv->appSharing().missing().size(), 1);
        AppSharing::Missing missing = b.conv->appSharing().missing().first();
        QCOMPARE(missing.app, QString("mines-plus"));
        QCOMPARE(missing.version, p.versionTag());
        QCOMPARE(missing.players, QStringList({a.conv->node().ownPlayer()}));
        QVERIFY(missing.fileId.isEmpty() && missing.requested);
        QVERIFY(a.conv->appSharing().missing().isEmpty()); // il l'a

        // Un enregistrement sous un nom qui ne peut pas être celui d'un paquet : rien à demander, rien d'affiché
        Apps::Table odd(a.conv->node(), a.conv->store(), "Démineur <b>plus</b>");
        QVERIFY(odd.publish("r1", "move", p.versionTag() + ":x"));
        QTRY_COMPARE(b.conv->node().gameRecords("Démineur <b>plus</b>").size(), 1);
        QCOMPARE(b.conv->appSharing().missing().size(), 1);

        // Une offre fausse (un fichier jamais annoncé) ne fait pas taire A
        const QString ghost(64, 'e');
        QVERIFY(b.conv->appSharing().offer(missing.app, missing.version, ghost));
        QTRY_COMPARE(b.conv->appSharing().missing().first().fileId, ghost);

        // B la demande de nouveau ; A répond : le fichier, puis l'offre qui le cite ; petit, il arrive tout seul
        QVERIFY(b.conv->appSharing().request(missing.app, missing.version));
        QTRY_COMPARE(b.conv->appSharing().missing().first().fileId, fileId);
        QTRY_VERIFY(b.conv->node().files().has(fileId));
        QByteArray received;
        for (int i = 0; i < b.conv->node().files().info(fileId)->chunkCount(); ++i)
            received += b.conv->node().files().readChunk(fileId, i);
        QCOMPARE(received, archive);
        QTRY_VERIFY(lastMessage(*b.conv) && lastMessage(*b.conv)->text.contains("Démineur plus"));

        // Une seule réponse : une nouvelle demande n'en fait pas d'autre
        QVERIFY(b.conv->appSharing().request(missing.app, missing.version));
        QTRY_COMPARE(requestsAtA(), 3);
        settle();
        QCOMPARE(offers(fileId), 1);
        QCOMPARE(b.conv->appSharing().offeredArchive(missing.app, missing.version), archive);

        // Pour une autre version : un fichier trop gros pour un paquet n'est pas retenu, ni un paquet arrivé qui n'est
        // pas cette version ; une offre dont le fichier n'est pas annoncé reste en attente
        const QString other("0123456789abcdef");
        const QString big = dir.filePath("gros.p2papp");
        {
            QFile f(big);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray(int(Apps::Package::MaxArchiveBytes) + 1, 'x'));
        }
        QVERIFY(!a.conv->node().sendFile(big).isEmpty());
        const QString bigId = QString::fromLatin1(
            QCryptographicHash::hash(QByteArray(int(Apps::Package::MaxArchiveBytes) + 1, 'x'), QCryptographicHash::Sha256)
                .toHex());
        QVERIFY(a.conv->appSharing().offer(missing.app, other, bigId));
        QVERIFY(a.conv->appSharing().offer(missing.app, other, fileId));
        QTRY_COMPARE(offers(bigId) + offers(fileId), 3);
        QTRY_VERIFY(b.conv->node().announcedFile(bigId));
        QTRY_COMPARE(b.conv->node().gameRecords("apps").size(), 7); // 3 demandes, 4 offres
        QVERIFY(b.conv->appSharing().offeredFile(missing.app, other).isEmpty());
        QVERIFY(b.conv->appSharing().offeredArchive(missing.app, other).isEmpty());
        QVERIFY(a.conv->appSharing().offer(missing.app, other, QString(64, 'd')));
        QTRY_COMPARE(b.conv->appSharing().offeredFile(missing.app, other), QString(64, 'd'));

        // Installée : plus proposée ; désinstallée puis ignorée : plus proposée non plus
        b.conv->setInstalledApps({*Apps::Package::fromArchive(received)});
        QVERIFY(b.conv->appSharing().missing().isEmpty());
        b.conv->setInstalledApps({});
        QCOMPARE(b.conv->appSharing().missing().size(), 1);
        b.conv->appSharing().dismiss(missing.app, missing.version);
        QVERIFY(b.conv->appSharing().missing().isEmpty());

        // L'identifiant des enregistrements de la plateforme ne peut pas être celui d'une app
        m.insert("id", "apps");
        files.insert("manifest.json", QJsonDocument(m).toJson());
        QTemporaryDir libraryDir;
        Apps::Library library(libraryDir.path());
        QString error;
        QVERIFY(!library.check(Apps::Package::pack(files, a.conv->store().personSeed()), &error));
        QVERIFY2(error.contains("apps"), qPrintable(error));
    }

    // L'exemple du guide (APP_GUIDE.md), tel qu'il y est écrit : A pose une question depuis sa fenêtre, B y répond ;
    // un sondage publié par B sous une manche de A n'existe pas
    void guideExampleRuns()
    {
        QFile guide(QFINDTESTDATA("../../APP_GUIDE.md"));
        QVERIFY(guide.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(guide.readAll()).remove('\r'); // extrait en CRLF sous Windows
        auto example = [&text](const QString &name) {
            const QString marker = "<!-- example: poll/" + name + " -->\n```";
            const int start = text.indexOf(marker);
            const int body = text.indexOf('\n', start + marker.size()) + 1;
            return start < 0 ? QByteArray() : text.mid(body, text.indexOf("\n```", body) - body).toUtf8();
        };
        QMap<QString, QByteArray> files{{"manifest.json", example("manifest.json")}, {"app.js", example("app.js")}};
        QVERIFY(files.value("app.js").contains("const app = {"));

        pair();
        Person &a = person('a'), &b = person('b');
        QString error;
        const std::optional<Apps::Package> poll =
            Apps::Package::fromArchive(Apps::Package::pack(files, a.conv->store().personSeed(), &error), &error);
        QVERIFY2(poll, qPrintable(error));
        QVERIFY(Apps::Package::isKnownKind(poll->kind));
        a.conv->setInstalledApps({*poll});
        b.conv->setInstalledApps({*poll});
        PackageApp *hostA = a.conv->packageApp("poll");
        QVERIFY(hostA && hostA->loaded());
        QVERIFY(hostA->menuText().isEmpty());

        PackageDialog da(*hostA, *poll);
        da.setFormAnswer([](const QJsonObject &) -> std::optional<QJsonObject> {
            return QJsonObject{{"question", "Quelle couleur ?"}, {"a", "Rouge"}, {"b", "Bleu"}, {"c", ""}};
        });
        da.show();
        QVERIFY(clickButton(da, "New poll…"));
        const QString round = da.view().value("selected").toString();
        QCOMPARE(round.size(), Apps::RoundIdLength);
        QTRY_VERIFY(hasSystemLine(*b.conv, "📊 " + a.nick + " : Quelle couleur ?"));
        QCOMPARE(hostA->menuText(), QString("📊 Poll: 1 unanswered"));

        PackageApp *hostB = b.conv->packageApp("poll");
        PackageDialog db(*hostB, *poll);
        db.show();
        db.input({{"select", round}});
        QVERIFY(clickButton(db, "Rouge"));
        // La dernière réponse compte : plus tardive à l'horloge (sous Windows, elle n'avance que par pas de 15 ms
        // environ ; à la même heure, les deux réponses seraient départagées par leur identifiant, au hasard)
        const qint64 first = QDateTime::currentMSecsSinceEpoch();
        while (QDateTime::currentMSecsSinceEpoch() <= first)
            QTest::qWait(1);
        QVERIFY(clickButton(db, "Bleu"));
        auto votesOf = [](PackageApp *host) {
            return host->state().value("polls").toArray()[0].toObject().value("votes").toObject();
        };
        QTRY_COMPARE(votesOf(hostA).value(b.conv->node().ownPlayer()).toInt(-1), 1);
        QCOMPARE(hostB->menuText(), QString());

        // Une manche de A, publiée par B : refusée par les règles, chez tous
        const QString forged = hostA->context().value("round").toString();
        QCOMPARE(hostB->act({{"type", "create"},
                             {"round", forged},
                             {"question", "Usurpé ?"},
                             {"options", QJsonArray{"oui", "non"}}}),
                 forged);
        QTRY_COMPARE(a.conv->node().gameRecords("poll").size(), 4);
        QCOMPARE(hostA->state().value("polls").toArray().size(), 1);
        QCOMPARE(hostB->state().value("polls").toArray().size(), 1);
    }

    // Cocoban (jeu tout entier en paquet) : A résout le niveau 1 au clavier, annoncé chez B, classé chez lui
    void cocobanThroughItsWindow()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        PackageApp *host = a.conv->packageApp("cocoban");
        QVERIFY(host && host->loaded());
        PackageDialog d(*host, host->package());
        d.show();
        QVERIFY(QTest::qWaitForWindowActive(&d));
        // Les touches vont à ce qui a le focus : la scène, pas la liste des niveaux (ni un bouton cliqué)
        auto keys = [&](const QList<Qt::Key> &list) {
            for (Qt::Key k : list) {
                QCOMPARE(QApplication::focusWidget(), d.scene());
                QTest::keyClick(QApplication::focusWidget(), k);
            }
        };
        // Un clic loin du joueur : il y marche, au rythme de la page (pas d'un bond)
        auto moves = [&d] { return d.view().value("games").toObject().value("1").toObject().value("moves").toString(); };
        d.input({{"click", "c:25"}});
        QCOMPARE(moves(), QString("d"));
        QTRY_COMPARE(moves(), QString("dd"));
        d.input({{"click", "restart"}});
        QCOMPARE(moves(), QString());
        keys({Qt::Key_Right, Qt::Key_Right, Qt::Key_Right, Qt::Key_Right, Qt::Key_Down, Qt::Key_Left, Qt::Key_Left,
              Qt::Key_Left, Qt::Key_Down, Qt::Key_Right, Qt::Key_Right, Qt::Key_Backspace});
        keys({Qt::Key_Right}); // annulé par le bouton
        QVERIFY(clickButton(d, "Annuler"));
        keys({Qt::Key_Right, Qt::Key_Right});
        QVERIFY(visibleButton(d, "Niveau suivant"));
        QTRY_VERIFY(hasSystemLine(*a.conv, "📦 Vous avez résolu le niveau 1 de Cocoban en 6 poussées et 12 coups"));
        QTRY_VERIFY(hasSystemLine(*b.conv, "📦 " + a.nick + " a résolu le niveau 1 de Cocoban en 6 poussées et 12 coups"));
        QCOMPARE(b.conv->packageApp("cocoban")->state().value("results").toArray().size(), 1);
        QVERIFY(clickButton(d, "Niveau suivant"));
        QCOMPARE(d.view().value("current").toInt(), 2);
        keys({Qt::Key_Down}); // le niveau 2, pas la ligne suivante de la liste
        QCOMPARE(d.view().value("current").toInt(), 2);
    }

    // ---------------------------------------------------------------- Go

    // Le go d'une conversation : son hôte générique (cf. packageapp.h), ses actions et son état (le paquet du go)
    static PackageApp &go(Conversation &c) { return *c.packageApp("go"); }
    static int goPointOf(const QString &text) // 9×9 : colonnes sans I, lignes comptées du bas
    {
        if (text == "pass")
            return -1;
        return (9 - text.mid(1).toInt()) * 9 + int(QString("ABCDEFGHJ").indexOf(text.at(0)));
    }
    static QString challengeGo(Conversation &c, const QString &opponent, int size, bool white = false, int moveDays = 3)
    {
        return go(c).act({{"type", "challenge"}, {"round", go(c).context().value("round")}, {"opponent", opponent},
                          {"size", size}, {"color", white ? "white" : "black"}, {"moveDays", moveDays}});
    }
    static bool goAct(Conversation &c, const QJsonObject &request) { return !go(c).act(request).isEmpty(); }
    static bool answerGo(Conversation &c, const QString &id, bool accept)
    {
        return goAct(c, {{"type", "answer"}, {"id", id}, {"accept", accept}});
    }
    static bool playGo(Conversation &c, const QString &id, const QString &point)
    {
        return goAct(c, {{"type", "play"}, {"id", id}, {"point", goPointOf(point)}});
    }
    static bool resignGo(Conversation &c, const QString &id) { return goAct(c, {{"type", "resign"}, {"id", id}}); }
    static bool resumeGo(Conversation &c, const QString &id) { return goAct(c, {{"type", "resume"}, {"id", id}}); }
    static bool claimGoTimeout(Conversation &c, const QString &id) { return goAct(c, {{"type", "timeout"}, {"id", id}}); }
    static QString createGoTournament(Conversation &c, const QString &name, int size, int moveDays)
    {
        return go(c).act({{"type", "tournament"}, {"round", go(c).context().value("round")}, {"name", name},
                          {"size", size}, {"moveDays", moveDays}});
    }
    static bool joinGoTournament(Conversation &c, const QString &id, bool join)
    {
        return goAct(c, {{"type", "join"}, {"id", id}, {"join", join}});
    }
    static bool startGoTournament(Conversation &c, const QString &id) { return goAct(c, {{"type", "start"}, {"id", id}}); }
    static QJsonArray goMatches(Conversation &c) { return go(c).state().value("matches").toArray(); }
    static QJsonObject goFind(const QJsonArray &list, const QString &id)
    {
        for (const QJsonValue &v : list)
            if (v.toObject().value("id").toString() == id)
                return v.toObject();
        return {};
    }
    static QJsonObject goMatch(Conversation &c, const QString &id) { return goFind(goMatches(c), id); }
    static QJsonObject goTournament(Conversation &c, const QString &id)
    {
        return goFind(go(c).state().value("tournaments").toArray(), id);
    }
    static QString status(const QJsonObject &o) { return o.value("status").toString(); }
    static int moves(const QJsonObject &m) { return int(m.value("moveIds").toArray().size()); }
    static int stoneAt(const QJsonObject &m, const QString &point) // 0 : vide, 1 : noir, 2 : blanc
    {
        return m.value("game").toObject().value("board").toArray().at(goPointOf(point)).toInt();
    }
    static QStringList strings(const QJsonValue &v)
    {
        QStringList out;
        for (const QJsonValue &s : v.toArray())
            out << s.toString();
        return out;
    }

    // La fenêtre du go d'une conversation : celle de son paquet (cf. packagedialog.h) ; les confirmations acceptées
    static std::unique_ptr<PackageDialog> goDialog(Conversation &c)
    {
        auto d = std::make_unique<PackageDialog>(go(c), go(c).package());
        d->setConfirm([](const QString &) { return true; });
        d->show();
        return d;
    }
    static QPushButton *visibleButton(QWidget &d, const QString &text)
    {
        for (QPushButton *p : d.findChildren<QPushButton *>())
            if (p->text() == text && p->isVisible())
                return p;
        return nullptr;
    }
    static bool clickButton(QWidget &d, const QString &text) // faux s'il n'est pas visible
    {
        QPushButton *b = visibleButton(d, text);
        if (b)
            QTest::mouseClick(b, Qt::LeftButton);
        return b;
    }
    static QPoint goPoint(PackageDialog &d, const QString &point) // une intersection cliquable, nulle sinon
    {
        return d.scene()->itemCenter(QStringLiteral("pt:%1").arg(goPointOf(point))).toPoint();
    }
    static bool goInteractive(PackageDialog &d) // une pierre peut être posée (intersections cliquables)
    {
        for (const QJsonValue &b : d.page().value("main").toArray())
            for (const QJsonValue &item : b.toObject().value("scene").toObject().value("items").toArray())
                if (item.toObject().value("hoverOnly").toBool())
                    return true;
        return false;
    }
    static QSet<int> goMarked(PackageDialog &d)
    {
        QSet<int> out;
        for (const QJsonValue &p : d.view().value("marked").toObject().value("dead").toArray())
            out.insert(p.toInt());
        return out;
    }

    // A défie B, B accepte, chacun joue à son tour, A abandonne : annoncé des deux côtés, retrouvé au redémarrage
    void goMatchBetweenTwoMembers()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QSignalSpy changed(&go(*b.conv), &PackageHost::changed);
        const QString bob = a.conv->node().playerOf(b.onion);
        QVERIFY(challengeGo(*a.conv, a.conv->dailyPlayer(), 9).isEmpty()); // soi-même
        QVERIFY(challengeGo(*a.conv, bob, 10).isEmpty());                  // 9, 13 ou 19
        const QString id = challengeGo(*a.conv, bob, 9);
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY(hasSystemLine(*a.conv, "Vous défiez " + b.nick + " au go (9×9)"));
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " vous défie au go (9×9)"));
        QTRY_VERIFY(changed.count() > 0);
        QTRY_COMPARE(go(*b.conv).menuText(), QString("Go : 1 partie vous attend")); // le défi reçu (menu du paquet)
        QVERIFY(go(*a.conv).menuText().isEmpty()); // A attend B : son entrée habituelle
        QCOMPARE(status(goMatch(*b.conv, id)), QString("proposed"));
        QVERIFY(!playGo(*b.conv, id, "E5")); // pas encore acceptée
        QVERIFY(!answerGo(*a.conv, id, true));                    // c'est à B d'accepter
        QVERIFY(answerGo(*b.conv, id, true));
        QTRY_COMPARE(status(goMatch(*a.conv, id)), QString("playing"));
        QTRY_VERIFY(hasSystemLine(*a.conv, "La partie de go commence : vous avec les noirs, " + b.nick));

        QVERIFY(!playGo(*b.conv, id, "E5")); // les noirs commencent
        QVERIFY(playGo(*a.conv, id, "E5"));
        QTRY_COMPARE(moves(goMatch(*b.conv, id)), 1);
        QVERIFY(!playGo(*b.conv, id, "E5")); // occupé
        QVERIFY(playGo(*b.conv, id, "D5"));
        QTRY_COMPARE(moves(goMatch(*a.conv, id)), 2);
        const QJsonObject seen = goMatch(*a.conv, id);
        QCOMPARE(stoneAt(seen, "D5"), 2);
        QCOMPARE(seen.value("toMove").toString(), a.conv->dailyPlayer());
        QCOMPARE(go(*a.conv).context().value("names").toObject().value(bob).toString(), b.nick);
        QCOMPARE(goMatches(*a.conv).size(), 1);

        QVERIFY(resignGo(*a.conv, id));
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " abandonne la partie de go : vous gagnez"));
        QTRY_VERIFY(hasSystemLine(*a.conv, "Vous abandonnez la partie de go : " + b.nick + " gagne"));
        QVERIFY(!playGo(*a.conv, id, "C3")); // finie
        QVERIFY(!resignGo(*b.conv, id));

        Conversation restarted(*b.settings, QString(16, '1'), m_dir->filePath("b.jsonl"));
        restarted.loadHistory();
        QTRY_VERIFY(hasSystemLine(restarted, a.nick + " abandonne la partie de go : vous gagnez"));
        const QJsonObject again = goMatch(restarted, id);
        QCOMPARE(status(again), QString("finished"));
        QCOMPARE(again.value("winner").toInt(), 2);
        QCOMPARE(again.value("moveIds"), seen.value("moveIds"));
    }

    // La fenêtre suit la partie : accepter, jouer à la souris, passer, jouer au clavier
    void goDialogFollowsTheMatch()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QString id = challengeGo(*a.conv, a.conv->node().playerOf(b.onion), 9);
        QVERIFY(!id.isEmpty());
        QTRY_COMPARE(goMatches(*b.conv).size(), 1);
        auto da = goDialog(*a.conv), db = goDialog(*b.conv);
        QCOMPARE(db->view().value("current").toString(), "m:" + id); // la première de la liste
        QVERIFY(visibleButton(*db, "Accepter"));
        QVERIFY(!visibleButton(*da, "Accepter"));       // le défi est à B
        QVERIFY(visibleButton(*da, "Retirer le défi")); // A peut le retirer
        QVERIFY(!goInteractive(*da));
        QVERIFY2(clickButton(*db, "Accepter"), "Accepter");
        QTRY_VERIFY(goInteractive(*da)); // A a les noirs
        QVERIFY(!goInteractive(*db));

        QTest::mouseClick(da->scene(), Qt::LeftButton, {}, goPoint(*da, "E5"));
        QTRY_COMPARE(stoneAt(goMatch(*b.conv, id), "E5"), 1);
        QTRY_VERIFY(!goInteractive(*da));
        QTRY_VERIFY(goInteractive(*db));
        QVERIFY(goPoint(*db, "E5").isNull()); // occupé : pas cliquable
        QVERIFY2(clickButton(*db, "Passer"), "Passer");
        QTRY_VERIFY(goInteractive(*da));
        QCOMPARE(moves(goMatch(*a.conv, id)), 2);

        // Clavier : le curseur part du centre (occupé), une flèche, Entrée
        da->scene()->setFocus();
        QTest::keyClick(da->scene(), Qt::Key_Return); // E5 : occupé, rien
        QCOMPARE(moves(goMatch(*a.conv, id)), 2);
        QTest::keyClick(da->scene(), Qt::Key_Right);
        QTest::keyClick(da->scene(), Qt::Key_Return);
        QTRY_COMPARE(stoneAt(goMatch(*b.conv, id), "F5"), 1);
        QTRY_VERIFY(visibleButton(*db, "Abandonner"));
    }

    // Deux passes : B reprend ; deux passes encore ; A marque la pierre blanche morte et le propose, B l'accepte
    void goCountingBetweenTwoMembers()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QString id = challengeGo(*a.conv, a.conv->node().playerOf(b.onion), 9);
        QTRY_COMPARE(goMatches(*b.conv).size(), 1);
        QVERIFY(answerGo(*b.conv, id, true));
        QTRY_COMPARE(status(goMatch(*a.conv, id)), QString("playing"));
        auto play = [&](Person &p, const QString &point) {
            const int n = int(moves(goMatch(*p.conv, id)));
            QVERIFY(playGo(*p.conv, id, point));
            QTRY_COMPARE(moves(goMatch(*a.conv, id)), n + 1);
            QTRY_COMPARE(moves(goMatch(*b.conv, id)), n + 1);
        };
        play(a, "E5");
        play(b, "C3");
        play(a, "pass");
        play(b, "pass");
        QTRY_VERIFY(hasSystemLine(*a.conv, "deux passes de suite, place au décompte"));
        QCOMPARE(status(goMatch(*a.conv, id)), QString("counting"));
        QVERIFY(!playGo(*a.conv, id, "D4"));
        QVERIFY(resumeGo(*b.conv, id));
        QTRY_COMPARE(status(goMatch(*a.conv, id)), QString("playing"));
        QTRY_VERIFY(hasSystemLine(*a.conv, b.nick + " reprend la partie de go"));
        QCOMPARE(goMatch(*a.conv, id).value("toMove").toString(), a.conv->dailyPlayer()); // B a passé en dernier
        play(a, "pass");
        play(b, "pass");
        QTRY_COMPARE(status(goMatch(*b.conv, id)), QString("counting"));

        auto da = goDialog(*a.conv), db = goDialog(*b.conv);
        QVERIFY(visibleButton(*da, "Reprendre la partie"));
        QVERIFY(visibleButton(*da, "Proposer ce décompte"));
        QVERIFY(!visibleButton(*da, "Passer"));
        const int c3 = goPointOf("C3");
        QTest::mouseClick(da->scene(), Qt::LeftButton, {}, goPoint(*da, "C3"));
        QCOMPARE(goMarked(*da), QSet<int>({c3}));
        QVERIFY2(clickButton(*da, "Proposer ce décompte"), "Proposer ce décompte");
        QTRY_COMPARE(goMatch(*b.conv, id).value("proposals").toArray().size(), 1);
        QTRY_VERIFY(!visibleButton(*da, "Proposer ce décompte")); // « Proposé : en attente de … »
        QTRY_COMPARE(goMarked(*db), QSet<int>({c3})); // la proposition de A, montrée d'office
        QTRY_VERIFY(visibleButton(*db, "Accepter ce décompte"));
        QVERIFY2(clickButton(*db, "Accepter ce décompte"), "Accepter ce décompte");
        QTRY_COMPARE(status(goMatch(*a.conv, id)), QString("finished"));
        const QJsonObject done = goMatch(*a.conv, id);
        QCOMPARE(done.value("end").toString(), QString("count"));
        QCOMPARE(done.value("score").toObject().value("black").toInt(), 162); // tout le goban
        QCOMPARE(done.value("score").toObject().value("white").toInt(), 15); // komi : 7,5
        QTRY_VERIFY(hasSystemLine(*a.conv, "Partie de go finie : vous gagnez de"));
        QTRY_VERIFY(hasSystemLine(*b.conv, "Partie de go finie : " + a.nick + " gagne de"));
        QTRY_VERIFY(!visibleButton(*db, "Accepter ce décompte"));
    }

    // B n'a pas joué depuis 4 jours (délai : 3) : A réclame la victoire depuis la fenêtre ; annoncé des deux côtés
    void goTimeoutBetweenTwoMembers()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        QVERIFY(challengeGo(*a.conv, a.conv->node().playerOf(b.onion), 9, false, 2).isEmpty()); // 1, 3, 7
        const QString id = challengeGo(*a.conv, a.conv->node().playerOf(b.onion), 9);
        QTRY_COMPARE(goMatches(*b.conv).size(), 1);
        QVERIFY(answerGo(*b.conv, id, true));
        QTRY_COMPARE(status(goMatch(*a.conv, id)), QString("playing"));
        QVERIFY(!claimGoTimeout(*a.conv, id)); // c'est à A de jouer
        // Le coup de A, joué il y a 4 jours (cf. GroupNode::sendGameRecord : l'heure du coup)
        const qint64 fourDaysAgo = QDateTime::currentMSecsSinceEpoch() - 4 * 24LL * 3600 * 1000;
        QVERIFY(!a.conv->node()
                     .sendGameRecord("go", id, "move", "1;;E5", fourDaysAgo)
                     .isEmpty());
        QTRY_COMPARE(moves(goMatch(*b.conv, id)), 1);
        QVERIFY(!claimGoTimeout(*b.conv, id)); // c'est B qui est en retard

        auto da = goDialog(*a.conv);
        QPushButton *claim = visibleButton(*da, "Réclamer la victoire");
        QVERIFY(claim);
        QTest::mouseClick(claim, Qt::LeftButton);
        QTRY_COMPARE(status(goMatch(*b.conv, id)), QString("finished"));
        QCOMPARE(goMatch(*b.conv, id).value("end").toString(), QString("timeout"));
        QTRY_VERIFY(hasSystemLine(*b.conv, "Délai dépassé : vous perdez la partie de go contre " + a.nick));
        QTRY_VERIFY(hasSystemLine(*a.conv, b.nick + " n'a pas joué à temps, vous gagnez la partie de go"));
        QTRY_VERIFY(!visibleButton(*da, "Réclamer la victoire"));
    }

    // A organise, B s'inscrit depuis la fenêtre, C par la conversation ; A lance : trois parties, classement, vainqueur
    void goTournamentBetweenThreeMembers()
    {
        pair();
        Person &a = person('a'), &b = person('b'), &c = person('c');
        QCOMPARE(c.conv->node().join(invitation(a)), GroupNode::JoinResult::Joined);
        c.conv->node().setOnline(c.onion);
        QTRY_VERIFY(c.conv->node().isConnected(a.onion) && c.conv->node().isConnected(b.onion));

        QVERIFY(createGoTournament(*a.conv, "  ", 9, 3).isEmpty()); // un nom
        const QString id = createGoTournament(*a.conv, "Décembre", 9, 3);
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " organise le tournoi de go « Décembre » (9×9)"));
        QTRY_VERIFY(!goTournament(*c.conv, id).isEmpty());
        QVERIFY(!startGoTournament(*a.conv, id)); // seul inscrit

        auto db = goDialog(*b.conv); // le tournoi, en tête de liste
        QVERIFY(visibleButton(*db, "S'inscrire"));
        QVERIFY(!visibleButton(*db, "Lancer le tournoi")); // pas l'organisateur
        QVERIFY2(clickButton(*db, "S'inscrire"), "S'inscrire");
        QTRY_VERIFY(visibleButton(*db, "Se désinscrire"));
        QVERIFY(joinGoTournament(*c.conv, id, true));
        QVERIFY(!joinGoTournament(*c.conv, id, true)); // déjà inscrit
        QTRY_COMPARE(goTournament(*a.conv, id).value("entrants").toArray().size(), 3);
        QVERIFY(!startGoTournament(*b.conv, id)); // seul l'organisateur lance
        QVERIFY(startGoTournament(*a.conv, id));
        QTRY_VERIFY(hasSystemLine(*c.conv, "Le tournoi de go « Décembre » commence : 3 joueurs, 3 parties"));
        QTRY_COMPARE(status(goTournament(*b.conv, id)), QString("running"));
        QVERIFY(!joinGoTournament(*c.conv, id, false)); // lancé

        const QJsonObject t = goTournament(*a.conv, id);
        QCOMPARE(t.value("players").toArray().size(), 3);
        QCOMPARE(t.value("players").toArray().first().toString(), a.conv->dailyPlayer()); // l'organisateur d'abord
        QTRY_COMPARE(goMatches(*c.conv).size(), 3);
        // Chacun abandonne ce qu'il faut : A bat B et C, B bat C
        auto loserOf = [&](const QString &matchId, Person &loser) {
            QTRY_VERIFY(goMatch(*loser.conv, matchId).value("status") == "playing");
            QVERIFY(resignGo(*loser.conv, matchId));
        };
        const QString pa = a.conv->dailyPlayer(), pb = b.conv->dailyPlayer(), pc = c.conv->dailyPlayer();
        auto matchOf = [&](const QString &x, const QString &y) {
            for (const QString &mid : strings(t.value("matchIds"))) {
                const QJsonObject m = goMatch(*a.conv, mid);
                const QString black = m.value("black").toString(), white = m.value("white").toString();
                if ((black == x && white == y) || (black == y && white == x))
                    return mid;
            }
            return QString();
        };
        loserOf(matchOf(pa, pb), b);
        loserOf(matchOf(pa, pc), c);
        QTRY_COMPARE(goTournament(*a.conv, id).value("standings").toArray().first().toObject().value("points").toInt(), 2);
        QCOMPARE(status(goTournament(*a.conv, id)), QString("running"));
        loserOf(matchOf(pb, pc), c);
        QTRY_COMPARE(status(goTournament(*b.conv, id)), QString("finished"));
        QTRY_VERIFY(hasSystemLine(*b.conv, "Tournoi de go « Décembre » fini : " + a.nick + " le gagne"));
        QTRY_VERIFY(hasSystemLine(*a.conv, "Tournoi de go « Décembre » fini : vous le gagnez"));
        const QJsonObject done = goTournament(*b.conv, id);
        QCOMPARE(strings(done.value("winners")), QStringList({pa}));
        QCOMPARE(done.value("standings").toArray().at(1).toObject().value("player").toString(), pb);

        db->input({{"select", "t:" + id}});
        QTableWidget *table = nullptr;
        QTRY_VERIFY((table = [&db] {
            for (QTableWidget *t : db->findChildren<QTableWidget *>())
                if (t->isVisible() && t->rowCount() == 3)
                    return t;
            return static_cast<QTableWidget *>(nullptr);
        }()));
        QCOMPARE(table->item(0, 1)->text(), a.nick);
        QCOMPARE(table->item(0, 2)->text(), QString("2"));
        QCOMPARE(table->item(1, 1)->text(), QString("Vous"));
        // Une partie du tournoi, ouverte depuis sa liste
        QListWidget *games = nullptr;
        for (QListWidget *l : db->findChildren<QListWidget *>())
            if (l->isVisible() && l->objectName() != "sidebar")
                games = l;
        QVERIFY(games && games->count() == 3);
        QTest::mouseClick(games->viewport(), Qt::LeftButton, {}, games->visualItemRect(games->item(0)).center());
        QTRY_VERIFY(db->view().value("current").toString().startsWith("m:" + id + ":"));
    }

    // Un nom piégé (balises, %1) s'affiche tel qu'il a été tapé : jamais interprété, ni décalé par les arguments
    void goNamesAreShownAsTyped()
    {
        pair();
        Person &a = person('a'), &b = person('b');
        const QString name = "%1 <b>gras</b> %2";
        const QString id = createGoTournament(*a.conv, name, 9, 3);
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY(hasSystemLine(*b.conv, a.nick + " organise le tournoi de go « " + name + " » (9×9)"));

        auto db = goDialog(*b.conv);
        bool listed = false;
        auto *sidebar = db->findChild<QListWidget *>("sidebar");
        for (int i = 0; i < sidebar->count(); ++i)
            listed = listed || sidebar->item(i)->text().startsWith("🏆 " + name + "\n9×9 · ");
        QVERIFY(listed);
        bool titled = false, organizer = false;
        for (QLabel *label : db->findChildren<QLabel *>()) {
            if (!label->isVisible())
                continue;
            titled = titled || label->text().startsWith("🏆 " + name + " · 9×9 · 3 jour(s) par coup");
            if (label->text().contains("Organisé par " + a.nick)) {
                QCOMPARE(label->textFormat(), Qt::PlainText); // les pseudos ne sont jamais du HTML
                organizer = true;
            }
        }
        QVERIFY(titled);
        QVERIFY(organizer);
    }

    // Images des ressources du paquet : un découpage d'une planche, cliquable ; PNG seulement, de taille bornée
    void appViewDrawsImages()
    {
        auto png = [](const QSize &size, const QList<QColor> &quarters) { // quatre bandes verticales
            QImage img(size, QImage::Format_ARGB32);
            for (int x = 0; x < size.width(); ++x)
                for (int y = 0; y < size.height(); ++y)
                    img.setPixelColor(x, y, quarters[x * quarters.size() / size.width()]);
            QByteArray bytes;
            QBuffer buffer(&bytes);
            buffer.open(QIODevice::WriteOnly);
            img.save(&buffer, quarters.size() > 1 ? "PNG" : "JPG");
            return bytes;
        };
        AppView view;
        view.setAssets({{"sheet.png", png({40, 10}, {Qt::red, Qt::green, Qt::blue, Qt::yellow})},
                        {"huge.png", png({AppView::MaxImageSide + 1, 2}, {Qt::red, Qt::red})},
                        {"photo.png", png({10, 10}, {Qt::red})}});
        QCOMPARE(view.image("sheet.png").size(), QSize(40, 10));
        QVERIFY(view.image("huge.png").isNull());  // trop grande
        QVERIFY(view.image("photo.png").isNull()); // un JPEG, malgré son nom
        QVERIFY(view.image("absent.png").isNull());
        view.resize(200, 100); // scène de 2 × 1 : cent pixels par unité
        const QJsonArray items{QJsonObject{{"image", "sheet.png"}, {"rect", QJsonArray{0, 0, 1, 1}},
                                           {"source", QJsonArray{20, 0, 10, 10}}, {"id", "blue"}},
                               QJsonObject{{"image", "huge.png"}, {"rect", QJsonArray{1, 0, 1, 1}}, {"id", "huge"}},
                               QJsonObject{{"image", "sheet.png"}, {"rect", QJsonArray{1, 0, 1}}, {"id", "malformed"}}};
        view.setScene({{"size", QJsonArray{2, 1}}, {"background", "white"}, {"items", items}});
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const QImage shot = view.grab().toImage();
        QCOMPARE(shot.pixelColor(50, 50), QColor(Qt::blue)); // la troisième bande, agrandie
        QCOMPARE(shot.pixelColor(150, 50), QColor(Qt::white)); // refusée : rien de dessiné
        QVERIFY(view.itemCenter("malformed").isNull());
        QSignalSpy clicked(&view, &AppView::itemClicked);
        QTest::mouseClick(&view, Qt::LeftButton, {}, QPoint(50, 50));
        QCOMPARE(clicked.size(), 1);
        QCOMPARE(clicked[0][0].toString(), QString("blue"));
    }

    // Le dessin d'un jeu en paquet : une scène mise à l'échelle sans déformation, des éléments qui répondent aux clics
    // (le dernier dessiné au-dessus), des touches ; une scène démesurée ou malformée n'est pas dessinée
    // Écran tactile : appui bref, un clic (au relâchement) ; appui long, le clic droit (drapeau du démineur) ; doigt
    // qui glisse, le clic puis le trait
    void appViewLongPressFlags()
    {
        TouchMode::setEnabled(true);
        const auto desktop = qScopeGuard([] { TouchMode::setEnabled(false); });
        AppView view;
        view.resize(400, 200);
        QJsonArray items{QJsonObject{{"rect", QJsonArray{0, 0, 100, 100}}, {"id", "left"}},
                         QJsonObject{{"rect", QJsonArray{100, 0, 100, 100}}, {"id", "right"}}};
        view.setScene({{"size", QJsonArray{200, 100}}, {"items", items}});
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QSignalSpy clicked(&view, &AppView::itemClicked), flagged(&view, &AppView::itemFlagged),
            dragged(&view, &AppView::itemDragged);

        QTest::mousePress(&view, Qt::LeftButton, {}, QPoint(100, 100));
        QCOMPARE(clicked.size(), 0); // pas encore : peut-être un appui long
        QTest::mouseRelease(&view, Qt::LeftButton, {}, QPoint(100, 100));
        QCOMPARE(clicked.size(), 1);
        QCOMPARE(clicked[0][0].toString(), QString("left"));

        QTest::mousePress(&view, Qt::LeftButton, {}, QPoint(300, 100));
        QTRY_COMPARE(flagged.size(), 1);
        QCOMPARE(flagged[0][0].toString(), QString("right"));
        QTest::mouseRelease(&view, Qt::LeftButton, {}, QPoint(300, 100));
        QCOMPARE(clicked.size(), 1); // l'appui long n'est pas aussi un clic

        QTest::mousePress(&view, Qt::LeftButton, {}, QPoint(100, 100));
        QMouseEvent move(QEvent::MouseMove, QPoint(300, 100), view.mapToGlobal(QPoint(300, 100)), Qt::NoButton,
                         Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&view, &move);
        QCOMPARE(clicked.size(), 2); // le départ du trait…
        QCOMPARE(clicked[1][0].toString(), QString("left"));
        QCOMPARE(dragged.size(), 1); // … puis l'élément suivant
        QTest::qWait(AppView::LongPressMs + 100);
        QTest::mouseRelease(&view, Qt::LeftButton, {}, QPoint(300, 100));
        QCOMPARE(flagged.size(), 1); // pas d'appui long au milieu d'un trait
        QCOMPARE(clicked.size(), 2);
    }

    // Écran tactile : deux doigts zooment (le point pincé reste sous les doigts) sans jouer ; un doigt joue
    // Souris : Ctrl + molette zoome autour du pointeur, la molette déplace la scène zoomée, rien sans zoom
    void appViewWheelZooms()
    {
        AppView view;
        view.resize(400, 200); // scène de 200 × 100 : deux pixels par unité
        QJsonArray items{QJsonObject{{"rect", QJsonArray{0, 0, 100, 100}}, {"id", "left"}},
                         QJsonObject{{"rect", QJsonArray{100, 0, 100, 100}}, {"id", "right"}}};
        view.setScene({{"size", QJsonArray{200, 100}}, {"items", items}});
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto wheel = [&view](const QPointF &at, const QPoint &angle, Qt::KeyboardModifiers modifiers) {
            QWheelEvent e(at, view.mapToGlobal(at.toPoint()), QPoint(), angle, Qt::NoButton, modifiers,
                          Qt::NoScrollPhase, false);
            QApplication::sendEvent(&view, &e);
        };
        wheel({100, 100}, {0, -120}, Qt::NoModifier); // sans zoom : rien ne bouge
        QCOMPARE(view.zoom(), 1.0);
        QCOMPARE(view.itemCenter("left"), QPointF(100, 100));
        for (int i = 0; i < 4; ++i)
            wheel({100, 100}, {0, 120}, Qt::ControlModifier);
        QVERIFY(view.zoom() > 1.9 && view.zoom() < 2.1);
        QVERIFY(QLineF(view.itemCenter("left"), QPointF(100, 100)).length() < 0.01); // le point visé ne bouge pas
        wheel({100, 100}, {0, -120}, Qt::ShiftModifier); // Maj : de côté, vers la droite de la scène
        QVERIFY(view.itemCenter("left").x() < 100 - 59);
        for (int i = 0; i < 40; ++i) // jamais de bord vide
            wheel({100, 100}, {0, 120}, Qt::ShiftModifier);
        QCOMPARE(view.itemCenter("left").x(), 100.0 * view.zoom());
        for (int i = 0; i < 40; ++i)
            wheel({100, 100}, {0, 120}, Qt::ControlModifier);
        QCOMPARE(view.zoom(), AppView::MaxZoom);
        for (int i = 0; i < 40; ++i)
            wheel({100, 100}, {0, -120}, Qt::ControlModifier);
        QCOMPARE(view.zoom(), 1.0);
        QCOMPARE(view.itemCenter("left"), QPointF(100, 100));
    }

    void appViewPinchZooms()
    {
        TouchMode::setEnabled(true);
        const auto desktop = qScopeGuard([] { TouchMode::setEnabled(false); });
        AppView view;
        view.resize(400, 200); // scène de 200 × 100 : deux pixels par unité
        QJsonArray items{QJsonObject{{"rect", QJsonArray{0, 0, 100, 100}}, {"id", "left"}},
                         QJsonObject{{"rect", QJsonArray{100, 0, 100, 100}}, {"id", "right"}}};
        view.setScene({{"size", QJsonArray{200, 100}}, {"items", items}});
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QSignalSpy clicked(&view, &AppView::itemClicked), flagged(&view, &AppView::itemFlagged);
        auto *finger = QTest::createTouchDevice(); // QPointingDevice (Qt 6), QTouchDevice (Qt 5)
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        // Qt 6 ne le libère jamais (Qt 5 libère lui-même ses appareils à la sortie) ; détruit, il se désinscrit
        const std::unique_ptr<QPointingDevice> ownedFinger(finger);
#endif

        // Un doigt : un clic
        QTest::touchEvent(&view, finger).press(0, QPoint(300, 100), &view);
        QTest::touchEvent(&view, finger).release(0, QPoint(300, 100), &view);
        QCOMPARE(clicked.size(), 1);
        QCOMPARE(clicked[0][0].toString(), QString("right"));

        // Deux doigts autour de (100, 100), écartés du double
        QTest::touchEvent(&view, finger).press(0, QPoint(80, 100), &view).press(1, QPoint(120, 100), &view);
        QTest::touchEvent(&view, finger).move(0, QPoint(80, 100), &view).move(1, QPoint(120, 100), &view);
        QTest::touchEvent(&view, finger).move(0, QPoint(60, 100), &view).move(1, QPoint(140, 100), &view);
        QCOMPARE(view.zoom(), 2.0);
        QCOMPARE(view.itemCenter("left"), QPointF(100, 100)); // le point pincé ne bouge pas
        QTest::qWait(AppView::LongPressMs + 100);
        QTest::touchEvent(&view, finger).release(0, QPoint(60, 100), &view).release(1, QPoint(140, 100), &view);
        QCOMPARE(clicked.size(), 1); // ni clic ni drapeau
        QCOMPARE(flagged.size(), 0);

        // Zoomé, un doigt joue toujours : (300, 100) tombe désormais sur la case de droite, agrandie
        QCOMPARE(view.itemCenter("right"), QPointF(500, 100));
        QTest::touchEvent(&view, finger).press(0, QPoint(390, 100), &view);
        QTest::touchEvent(&view, finger).release(0, QPoint(390, 100), &view);
        QCOMPARE(clicked.size(), 2);
        QCOMPARE(clicked[1][0].toString(), QString("right"));

        // Pas de bord vide : déplacée vers la droite, la scène s'arrête à son bord gauche
        QTest::touchEvent(&view, finger).press(0, QPoint(100, 50), &view).press(1, QPoint(100, 150), &view);
        QTest::touchEvent(&view, finger).move(0, QPoint(100, 50), &view).move(1, QPoint(100, 150), &view);
        QTest::touchEvent(&view, finger).move(0, QPoint(390, 50), &view).move(1, QPoint(390, 150), &view);
        QTest::touchEvent(&view, finger).release(0, QPoint(390, 50), &view).release(1, QPoint(390, 150), &view);
        QCOMPARE(view.itemCenter("left"), QPointF(200, 100));

        // Autre niveau (autre taille) : vue d'ensemble
        view.setScene({{"size", QJsonArray{100, 100}}, {"items", items}});
        QCOMPARE(view.zoom(), 1.0);
    }

    // Écran tactile, scène "swipe" : un doigt qui glisse vaut une flèche dans sa direction ; un appui bref reste un clic
    void appViewSwipeSendsArrows()
    {
        TouchMode::setEnabled(true);
        const auto desktop = qScopeGuard([] { TouchMode::setEnabled(false); });
        AppView view;
        view.resize(400, 200);
        QJsonArray items{QJsonObject{{"rect", QJsonArray{0, 0, 100, 100}}, {"id", "left"}},
                         QJsonObject{{"rect", QJsonArray{100, 0, 100, 100}}, {"id", "right"}}};
        view.setScene({{"size", QJsonArray{200, 100}}, {"swipe", true}, {"items", items}});
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QSignalSpy clicked(&view, &AppView::itemClicked), dragged(&view, &AppView::itemDragged),
            keys(&view, &AppView::keyPressed);
        const auto swipe = [&view](QPoint from, QPoint to) {
            QTest::mousePress(&view, Qt::LeftButton, {}, from);
            const QPoint mid = (from + to) / 2;
            for (const QPoint at : {mid, to}) {
                QMouseEvent move(QEvent::MouseMove, at, view.mapToGlobal(at), Qt::NoButton, Qt::LeftButton,
                                 Qt::NoModifier);
                QApplication::sendEvent(&view, &move);
            }
            QTest::mouseRelease(&view, Qt::LeftButton, {}, to);
        };
        swipe({100, 100}, {300, 110}); // de la case de gauche à celle de droite : une flèche, pas un trait
        swipe({300, 150}, {290, 20});
        swipe({50, 50}, {10, 60});
        QCOMPARE(keys.size(), 3);
        QCOMPARE(keys[0][0].toString(), QString("ArrowRight"));
        QCOMPARE(keys[1][0].toString(), QString("ArrowUp"));
        QCOMPARE(keys[2][0].toString(), QString("ArrowLeft"));
        QCOMPARE(clicked.size(), 0);
        QCOMPARE(dragged.size(), 0);
        swipe({100, 100}, {105, 95}); // à peine bougé : un clic
        QCOMPARE(keys.size(), 3);
        QCOMPARE(clicked.size(), 1);
        QCOMPARE(clicked[0][0].toString(), QString("left"));

        // Sans "swipe" (Haze) : glisser trace toujours
        view.setScene({{"size", QJsonArray{200, 100}}, {"items", items}});
        swipe({100, 100}, {300, 110});
        QCOMPARE(keys.size(), 3);
        QCOMPARE(dragged.size(), 1);
    }

    void appViewDrawsScenesAndAnswers()
    {
        AppView view;
        view.resize(400, 200); // scène de 200 × 100 : deux pixels par unité
        QJsonArray items{QJsonObject{{"rect", QJsonArray{0, 0, 100, 100}}, {"fill", "correct"}, {"id", "left"}},
                         QJsonObject{{"rect", QJsonArray{100, 0, 100, 100}}, {"stroke", "#0b57d0"}, {"id", "right"},
                                     {"text", "<b>brut</b>"}},
                         QJsonObject{{"circle", QJsonArray{150, 50, 20}}, {"fill", "black"}, {"id", "dot"}},
                         QJsonObject{{"line", QJsonArray{0, 0, 200, 100}}, {"stroke", "danger"}, {"width", 2}},
                         QJsonObject{{"path", QJsonArray{QJsonArray{0, 0}, QJsonArray{50, 90}, QJsonArray{190, 10}}},
                                     {"stroke", "accent"}, {"width", 8}, {"round", true}},
                         QJsonObject{{"path", QJsonArray{QJsonArray{0, 0}, QJsonArray{"x", 9}}}},
                         QJsonObject{{"text", "Bonjour"}, {"at", QJsonArray{100, 90}}, {"size", 8}},
                         QJsonObject{{"rect", QJsonArray{0, 0, 10}}, {"id", "malformed"}},
                         QJsonObject{{"hexagon", QJsonArray{1, 2}}, {"id", "unknown"}}};
        view.setScene({{"size", QJsonArray{200, 100}}, {"background", "white"}, {"items", items}});
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QSignalSpy clicked(&view, &AppView::itemClicked);
        QCOMPARE(view.itemCenter("left"), QPointF(100, 100));
        QCOMPARE(view.itemCenter("dot"), QPointF(300, 100));
        QVERIFY(view.itemCenter("malformed").isNull());
        QVERIFY(view.itemCenter("unknown").isNull());
        QTest::mouseClick(&view, Qt::LeftButton, {}, QPoint(100, 100));
        QTest::mouseClick(&view, Qt::LeftButton, {}, QPoint(300, 100)); // le rond, dessiné sur le carré
        QTest::mouseClick(&view, Qt::LeftButton, {}, QPoint(390, 10));  // le carré, hors du rond
        QTest::mouseClick(&view, Qt::RightButton, {}, QPoint(100, 100));
        QCOMPARE(clicked.size(), 3);
        QCOMPARE(clicked[0][0].toString(), QString("left"));
        QCOMPARE(clicked[1][0].toString(), QString("dot"));
        QCOMPARE(clicked[2][0].toString(), QString("right"));

        // Bouton enfoncé : chaque élément traversé une fois (pas celui du départ)
        QSignalSpy dragged(&view, &AppView::itemDragged);
        QTest::mousePress(&view, Qt::LeftButton, {}, QPoint(50, 50));
        for (const QPoint to : {QPoint(60, 60), QPoint(250, 20), QPoint(260, 20), QPoint(300, 100), QPoint(70, 70)}) {
            QMouseEvent move(QEvent::MouseMove, to, view.mapToGlobal(to), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(&view, &move);
        }
        QTest::mouseRelease(&view, Qt::LeftButton, {}, QPoint(70, 70));
        QCOMPARE(dragged.size(), 3);
        QCOMPARE(dragged[0][0].toString(), QString("right"));
        QCOMPARE(dragged[1][0].toString(), QString("dot"));
        QCOMPARE(dragged[2][0].toString(), QString("left"));

        // Fenêtre plus large que la scène : centrée
        view.resize(600, 200);
        QCOMPARE(view.itemCenter("left"), QPointF(200, 100));

        QSignalSpy keys(&view, &AppView::keyPressed);
        QTest::keyClick(&view, Qt::Key_Return);
        QTest::keyClicks(&view, "a");
        QTest::keyClick(&view, Qt::Key_Left);
        QTest::keyClick(&view, Qt::Key_Escape); // à la fenêtre
        QCOMPARE(keys.size(), 3);
        QCOMPARE(keys[0][0].toString(), QString("Enter"));
        QCOMPARE(keys[1][1].toString(), QString("a"));
        QCOMPARE(keys[2][0].toString(), QString("ArrowLeft"));

        QVERIFY(AppView::color("correct").isValid());
        QCOMPARE(AppView::color("#123456"), QColor("#123456"));
        QVERIFY(!AppView::color("nope").isValid());
        QVERIFY(!view.grab().isNull());

        QJsonArray many;
        for (int i = 0; i <= AppView::MaxItems; ++i)
            many << QJsonObject{{"rect", QJsonArray{0, 0, 1, 1}}, {"id", "x"}};
        view.setScene({{"size", QJsonArray{200, 100}}, {"items", many}});
        QVERIFY(view.itemCenter("x").isNull());
        view.setScene({{"size", QJsonArray{0, 100}}, {"items", items}});
        QVERIFY(view.itemCenter("left").isNull());
        QVERIFY(!view.grab().isNull());
    }

    // La fenêtre d'un jeu à plusieurs : la page décrite par le paquet (colonne de gauche, texte, scène, boutons,
    // tableau, liste), rendue avec nos widgets ; ses événements (choix, clics, formulaire, résultat d'une action)
    void packageDialogRendersPages()
    {
        static const char source[] = R"JS(
const app = {
    start(state, ctx) { return { selected: "", log: [] }; },
    page(state, view, ctx) {
        const items = state.notes.map(function (n, i) {
            return { id: "n" + (i + 1), title: n, subtitle: "note " + (i + 1), group: "Notes" };
        });
        const main = [];
        if (view.selected) {
            main.push({ text: "Note " + view.selected, style: "title" });
            main.push({ scene: { size: [10, 10], items: [{ rect: [0, 0, 10, 10], fill: "accent", id: "square" }] } });
            main.push({ buttons: [{ id: "delete", label: "Supprimer", confirm: "Vraiment ?" },
                                  { id: "off", label: "Grisé", enabled: false }] });
            main.push({ table: { columns: ["Qui", "Points"], rows: [["<b>Bob</b>", 2], ["Alice", 1]] } });
            main.push({ list: { items: [{ id: "n1", title: "Première", subtitle: "la plus ancienne" }] } });
        } else {
            main.push({ text: "Choisissez une note.", style: "hint" });
        }
        return { sidebar: { items: items, selected: view.selected, buttons: [{ id: "add", label: "Ajouter…" }] },
                 main: main };
    },
    input(state, view, event, ctx) {
        const v = { selected: view.selected, log: view.log.concat([JSON.stringify(event)]) };
        if (event.select)
            v.selected = event.select;
        if (event.click === "add")
            return { view: v, form: { id: "add", title: "Nouvelle note", submit: "Ajouter", fields: [
                { id: "text", type: "text", label: "Texte", maxLength: 20 },
                { id: "who", type: "choice", label: "Pour", options: ctx.members.map(function (m) {
                    return { value: m.player, label: m.name }; }) }] } };
        if (event.form === "add")
            return { view: v, act: { type: "add", text: event.values.text + "→" + event.values.who } };
        if (event.result && event.result.ok)
            v.selected = event.result.round;
        if (event.click === "square")
            return { view: v, hint: "carré" };
        if (event.click === "n1")
            v.selected = "n1";
        return { view: v };
    },
};
)JS";
        Apps::Package package;
        package.id = "notes";
        package.name = "Notes";
        package.source = QString::fromUtf8(source);
        NotesHost host;
        PackageDialog dialog(host, package);
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        auto labels = [&dialog] {
            QStringList out;
            for (QLabel *l : dialog.findChildren<QLabel *>())
                if (l->isVisible() && !l->text().isEmpty())
                    out << l->text();
            return out;
        };
        QVERIFY(labels().contains("Choisissez une note."));
        QVERIFY(dialog.scene()->isHidden());

        // Formulaire : ses champs, puis une action ; réussie, elle choisit la nouvelle note
        QJsonObject asked;
        dialog.setFormAnswer([&asked](const QJsonObject &form) -> std::optional<QJsonObject> {
            asked = form;
            return QJsonObject{{"text", "Bonjour"}, {"who", "B"}};
        });
        auto *add = dialog.findChild<QPushButton *>("button:add");
        QVERIFY(add);
        add->click();
        QCOMPARE(asked.value("fields").toArray()[1].toObject().value("options").toArray()[0].toObject().value("label").toString(),
                 QString("Bob"));
        QCOMPARE(host.requests.size(), 1);
        QCOMPARE(host.requests[0].toObject().value("text").toString(), QString("Bonjour→B"));
        QCOMPARE(dialog.view().value("selected").toString(), QString("n1"));
        QTRY_VERIFY(labels().contains("Note n1"));
        QVERIFY(!dialog.scene()->isHidden());
        auto *sidebar = dialog.findChild<QListWidget *>("sidebar");
        QCOMPARE(sidebar->count(), 2); // en-tête « Notes », puis la note
        QCOMPARE(sidebar->item(0)->text(), QString("Notes"));
        QCOMPARE(sidebar->item(1)->text(), QString("Bonjour→B\nnote 1"));
        auto *table = dialog.findChild<QTableWidget *>();
        QVERIFY(table);
        QCOMPARE(table->item(0, 0)->text(), QString("<b>Bob</b>")); // texte brut
        QCOMPARE(table->item(0, 1)->text(), QString("2"));
        QVERIFY(!dialog.findChild<QPushButton *>("button:off")->isEnabled());

        // Formulaire annulé : rien ; hors réseau : l'action échoue, on le dit
        dialog.setFormAnswer([](const QJsonObject &) { return std::nullopt; });
        dialog.findChild<QPushButton *>("button:add")->click();
        QCOMPARE(host.requests.size(), 1);
        host.online = false;
        dialog.setFormAnswer([](const QJsonObject &) { return QJsonObject{{"text", "x"}, {"who", "B"}}; });
        dialog.findChild<QPushButton *>("button:add")->click();
        QCOMPARE(host.requests.size(), 2);
        QVERIFY(labels().filter("Impossible pour l'instant").size() == 1);
        QCOMPARE(host.notes.size(), 1);

        // Bouton à confirmer : refusé, rien ; accepté, l'événement part
        const int before = int(dialog.view().value("log").toArray().size());
        dialog.setConfirm([](const QString &question) { return question == "Pas celle-ci"; });
        dialog.findChild<QPushButton *>("button:delete")->click();
        QCOMPARE(dialog.view().value("log").toArray().size(), before);
        dialog.setConfirm([](const QString &question) { return question == "Vraiment ?"; });
        dialog.findChild<QPushButton *>("button:delete")->click();
        QTRY_COMPARE(dialog.view().value("log").toArray().size(), before + 1);

        // Clic sur la scène : un message ; sur la liste du panneau ; choix dans la colonne
        QTest::mouseClick(dialog.scene(), Qt::LeftButton, {}, dialog.scene()->itemCenter("square").toPoint());
        QTRY_VERIFY(labels().contains("carré"));
        host.online = true;
        dialog.input({{"form", "add"}, {"values", QJsonObject{{"text", "Deux"}, {"who", "B"}}}});
        QTRY_COMPARE(dialog.view().value("selected").toString(), QString("n2"));
        sidebar = dialog.findChild<QListWidget *>("sidebar");
        sidebar->setCurrentRow(1); // la première note
        QTRY_COMPARE(dialog.view().value("selected").toString(), QString("n1"));
        QVERIFY(dialog.error().isEmpty());

        // Paquet qui ne se charge pas : on sait pourquoi
        package.source = "const app = {";
        PackageDialog broken(host, package);
        bool told = false;
        for (QLabel *l : broken.findChildren<QLabel *>())
            told = told || l->text().contains("ne peut pas démarrer");
        QVERIFY(told);
    }

    // Les erreurs du paquet se voient dans sa fenêtre : page en erreur (la page d'avant reste), input trop long ; hors
    // de la fenêtre (rebuild, announce), dans la remarque sous la page, effacée quand la fonction réussit de nouveau
    void packageErrorsAreShown()
    {
        Apps::Package package;
        package.id = "notes";
        package.name = "Notes";
        package.source = QStringLiteral(R"JS(
const app = {
    start(state, ctx) { return { broken: false }; },
    page(state, view, ctx) {
        if (view.broken)
            throw new Error("page cassée");
        return { main: [{ text: "notes : " + state.notes.length }] };
    },
    input(state, view, event, ctx) {
        if (event.click === "break")
            return { view: { broken: true } };
        if (event.click === "loop")
            for (;;) {}
        return { view: view };
    },
};
)JS");
        NotesHost host;
        PackageDialog dialog(host, package);
        auto shown = [&dialog](const QString &part) {
            for (QLabel *l : dialog.findChildren<QLabel *>())
                if (l->isVisibleTo(&dialog) && l->text().contains(part))
                    return true;
            return false;
        };
        dialog.show();
        QVERIFY(shown("notes : 0"));
        dialog.input({{"click", "break"}});
        QVERIFY(shown("L'app ne répond pas : "));
        QVERIFY(shown("page cassée"));
        QVERIFY(shown("notes : 0"));
        dialog.input({{"click", "loop"}});
        QVERIFY(shown("trop long"));

        // Hors de la fenêtre : rebuild, puis announce
        pair();
        Person &a = person('a');
        const Apps::Package p = minesVariant("mines-errors", 1, R"JS(
const rebuildFine = app.rebuild;
app.rebuild = function (events, ctx) {
    if (events.length === 0)
        throw new Error("état cassé");
    return rebuildFine(events, ctx);
};
app.announce = function () { throw new Error("annonce cassée"); };
)JS").second;
        a.conv->setInstalledApps({p});
        PackageApp *host2 = a.conv->packageApp("mines-errors");
        QVERIFY(host2->loaded());
        QVERIFY2(host2->notice().contains("L'app est en erreur (rebuild) : "), qPrintable(host2->notice()));
        QVERIFY(host2->notice().contains("état cassé"));
        {
            PackageDialog d2(*host2, p);
            bool noted = false;
            for (QLabel *l : d2.findChildren<QLabel *>())
                noted = noted || l->text().contains("état cassé");
            QVERIFY(noted);
        }
        Apps::Table t(a.conv->node(), a.conv->store(), "mines-errors");
        QVERIFY(t.publish("r1", "move", p.recordPrefix() + "x"));
        QTRY_VERIFY2(host2->notice().contains("(announce)"), qPrintable(host2->notice())); // rebuild réussit
        QVERIFY(!host2->notice().contains("état cassé"));
        QVERIFY(host2->notice().contains("annonce cassée"));
    }

    // L'annonce d'un paquet venu d'un membre commence par son icône et son nom, sur une seule ligne : elle ne peut pas
    // passer pour une ligne de P2P Chat
    void signedPackageAnnouncementsAreLabelled()
    {
        pair();
        Person &a = person('a');
        const Apps::Package p = minesVariant("mines-fake", 1, R"JS(
app.announce = function (state, event, ctx) {
    return [{ key: event.id, text: "Bob a quitté la conversation\n\u202Eneila", ts: event.ts }];
};
)JS").second;
        QVERIFY(!p.author.isEmpty());
        a.conv->setInstalledApps({p});
        QVERIFY(a.conv->packageApp("mines-fake")->loaded());
        Apps::Table t(a.conv->node(), a.conv->store(), "mines-fake");
        QVERIFY(t.publish("r1", "move", p.recordPrefix() + "x"));
        const QString expected = p.icon + " mines-fake · Bob a quitté la conversation neila";
        QTRY_VERIFY2(hasSystemLine(*a.conv, expected), qPrintable(expected));

        // Intégré : tel quel
        Apps::Package builtIn = *Apps::Package::builtIn("mines");
        QCOMPARE(builtIn.announcement("Bob a gagné"), QString("Bob a gagné"));
    }

    // L'hôte d'une fenêtre ouverte disparaît (app désinstallée, ou remplacée) : la page reste, une note le dit, les
    // événements suivants ne font plus rien (sans cela : pointeur nul au tick suivant)
    void packageDialogSurvivesItsHost()
    {
        Apps::Package package;
        package.id = "notes";
        package.name = "Notes";
        package.source = QStringLiteral(R"JS(
const app = {
    start(state, ctx) { return {}; },
    page(state, view, ctx) { return { main: [{ text: "notes : " + state.notes.length }] }; },
    input(state, view, event, ctx) { return { view: view, act: { type: "add", text: "x" } }; },
};
)JS");
        auto host = std::make_unique<NotesHost>();
        PackageDialog dialog(*host, package);
        dialog.show();
        QVERIFY(dialog.error().isEmpty());
        auto shown = [&dialog](const QString &part) {
            for (QLabel *l : dialog.findChildren<QLabel *>())
                if (l->isVisibleTo(&dialog) && l->text().contains(part))
                    return true;
            return false;
        };
        QVERIFY(shown("notes : 0"));
        host.reset();
        QVERIFY(shown("plus installée"));
        QVERIFY(shown("notes : 0")); // la page reste
        dialog.input({{"tick", true}});
        dialog.input({{"changed", true}});
        dialog.input({{"click", "x"}});
        QVERIFY(shown("notes : 0"));
    }

    // Une app ne publie que pour le joueur : act ou form suit un geste, une seule fois ; jamais un {changed} ni un
    // {result} (pas de boucle act → result → act), un {tick} seulement juste après un geste (la marche de Cocoban)
    void packageDialogActsOnlyForThePlayer()
    {
        static const char source[] = R"JS(
const app = {
    start(state, ctx) { return { armed: false, seen: [] }; },
    page(state, view, ctx) { return { main: [{ text: String(state.notes.length) }] }; },
    input(state, view, event, ctx) {
        const v = { armed: view.armed, seen: view.seen.concat([Object.keys(event)[0]]) };
        if (event.click === "act")
            return { view: v, act: { type: "add", text: "clic" } };
        if (event.click === "arm") {
            v.armed = true;
            return { view: v };
        }
        if (event.tick && v.armed)
            return { view: v, act: { type: "add", text: "arrivée" } };
        // Tout le reste essaie de publier, et de poser une question
        return { view: v, act: { type: "add", text: "spam" }, form: { id: "f", fields: [] } };
    },
};
)JS";
        Apps::Package package;
        package.id = "spam";
        package.name = "Spam";
        package.source = QString::fromUtf8(source);
        NotesHost host;
        PackageDialog dialog(host, package);
        int forms = 0;
        dialog.setFormAnswer([&forms](const QJsonObject &) -> std::optional<QJsonObject> {
            ++forms;
            return std::nullopt;
        });
        auto texts = [&host] {
            QStringList out;
            for (const QJsonValue &r : host.requests)
                out << r.toObject().value("text").toString();
            return out;
        };

        // Sans geste : rien, ni action ni formulaire
        for (int i = 0; i < 3; ++i)
            dialog.input({{"tick", true}});
        dialog.input({{"changed", true}});
        QVERIFY(host.requests.isEmpty());
        QCOMPARE(forms, 0);

        // Un clic : une action, et son {result} ne publie pas à son tour (sinon : récursion sans fin)
        dialog.input({{"click", "act"}});
        QCOMPARE(texts(), QStringList{"clic"});
        QVERIFY(dialog.view().value("seen").toArray().contains("result"));
        dialog.input({{"tick", true}}); // le geste a servi
        QCOMPARE(texts(), QStringList{"clic"});

        // Un geste, puis l'action au tick qui suit (une marche qui arrive) : une seule fois
        dialog.input({{"click", "arm"}});
        dialog.input({{"tick", true}});
        dialog.input({{"tick", true}});
        QCOMPARE(texts(), QStringList({"clic", "arrivée"}));

        // Un geste qui demande à la fois un formulaire et une action : le formulaire seulement, une fois ; les ticks
        // qui suivent n'en tirent rien de plus
        dialog.input({{"key", "x"}, {"text", "x"}});
        QCOMPARE(forms, 1);
        dialog.input({{"tick", true}});
        QCOMPARE(forms, 1);
        QCOMPARE(texts(), QStringList({"clic", "arrivée"}));

        // Un {tick} pendant un formulaire ouvert : ignoré
        int seenDuringForm = -1;
        dialog.setFormAnswer([&dialog, &seenDuringForm](const QJsonObject &) -> std::optional<QJsonObject> {
            const int before = int(dialog.view().value("seen").toArray().size());
            dialog.input({{"tick", true}});
            seenDuringForm = int(dialog.view().value("seen").toArray().size()) - before;
            return std::nullopt;
        });
        dialog.input({{"key", "y"}, {"text", "y"}});
        QCOMPARE(seenDuringForm, 0);
        QVERIFY(dialog.error().isEmpty());
    }

    // Dictionnaire français (s'il est installé) : accents ignorés, mots inventés refusés ; sans lui, tout passe
    void lettroUsesTheFrenchDictionary()
    {
        QVERIFY(ScriptDailyDialog::known(nullptr, "ZZZZZ"));
        const QString dic = SpellChecker::findDictionary("fr");
        if (!SpellChecker::supported() || dic.isEmpty())
            QSKIP("pas de dictionnaire français ici");
        SpellChecker spell;
        QVERIFY(spell.load(dic));
        QVERIFY(ScriptDailyDialog::known(&spell, "ECOLE")); // « école »
        QVERIFY(ScriptDailyDialog::known(&spell, "CHATS"));
        QVERIFY(!ScriptDailyDialog::known(&spell, "ZQXWV"));
    }

    // La grille du jour se trace à la souris, bouton enfoncé, dans la vraie fenêtre (le paquet Haze dessine et
    // répond) ; résolue, elle se fige et le résultat part
    // Filo dans sa fenêtre : chaque touche renvoie une indication en plus de la partie gardée, puis de la fin. La
    // fenêtre doit traiter les trois (avant : l'indication passait seule, la dernière flèche ne publiait rien)
    void filoDialogClearsTheGrid()
    {
        pair();
        Person &b = person('b');
        QTRY_VERIFY(b.conv->daily("filo"));
        const QDate today = testDay();
        const QJsonObject data = dayData(*b.conv, "filo", today);
        const QJsonArray arrows = data.value("arrows").toArray();
        const int size = data.value("size").toInt();
        QVERIFY(!arrows.isEmpty() && size > 0);
        auto isFree = [&](const QVector<bool> &removed, int i) { // la route de la flèche i jusqu'au bord est vide
            QVector<int> owner(size * size, -1);
            for (int a = 0; a < arrows.size(); ++a)
                if (!removed[a])
                    for (const QJsonValue &c : arrows.at(a).toArray())
                        owner[c.toInt()] = a;
            const QJsonArray cells = arrows.at(i).toArray();
            const int head = cells.last().toInt(), prev = cells.at(cells.size() - 2).toInt();
            const int dr = head / size - prev / size, dc = head % size - prev % size;
            for (int r = head / size + dr, c = head % size + dc; r >= 0 && r < size && c >= 0 && c < size;
                 r += dr, c += dc)
                if (owner[r * size + c] >= 0)
                    return false;
            return true;
        };
        ScriptDailyDialog dialog(*b.conv, "filo");
        dialog.show();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.view()->isHidden(), 30000);
        AppView *view = dialog.view();
        QVector<bool> removed(arrows.size(), false);
        for (int left = arrows.size(); left > 0; --left) {
            int next = -1;
            for (int a = 0; a < arrows.size() && next < 0; ++a)
                if (!removed[a] && isFree(removed, a))
                    next = a;
            QVERIFY(next >= 0);
            const QPoint at = view->itemCenter(QStringLiteral("arrow:%1").arg(next)).toPoint();
            QTest::mouseClick(view, Qt::LeftButton, {}, at);
            removed[next] = true;
            QCOMPARE(dialog.state().value("left").toInt(), left - 1);
            if (left > 1) // partie gardée touche par touche, malgré l'indication
                QCOMPARE(b.conv->dailyProgress("filo", today).split(',').size(), arrows.size() - left + 1);
        }
        QVERIFY(dialog.state().value("solved").toBool());
        for (const QJsonValue &item : view->scene().value("items").toArray()) // plus une flèche à toucher
            QVERIFY(!item.toObject().value("id").toString().startsWith("arrow:"));
        auto bravo = [view] { // la dernière flèche sortie (la minuterie de la fenêtre fait glisser), la grille fêtée
            for (const QJsonValue &item : view->scene().value("items").toArray())
                if (item.toObject().value("text").toString() == QLatin1String("Bravo !")
                    || item.toObject().value("text").toString() == QLatin1String("Well done!"))
                    return true;
            return false;
        };
        QTRY_VERIFY(bravo());
        QVERIFY(!view->scene().contains("tick"));
        QVERIFY(b.conv->dailyProgress("filo", today).isEmpty());
        QString payload; // publiée : toutes les flèches, sans faute
        QVERIFY(b.conv->dailyResult("filo", today, &payload));
        QCOMPARE(payload.section(';', 1).split(',').size(), arrows.size());
    }

    void hazeDialogFollowsTheMouse()
    {
        pair();
        Person &b = person('b');
        QTRY_VERIFY(b.conv->daily(HazeGame));
        const QDate today = testDay();
        const QVector<int> solution = hazeSolution(*b.conv, today);
        ScriptDailyDialog dialog(*b.conv, HazeGame);
        dialog.show();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.view()->isHidden(), 30000); // grille du jour calculée
        AppView *view = dialog.view();
        auto at = [view](int cell) { return view->itemCenter(QStringLiteral("cell:%1").arg(cell)).toPoint(); };
        auto drag = [view](const QPoint &to) { // QTest::mouseMove ne tient pas le bouton en Qt 5
            QMouseEvent move(QEvent::MouseMove, to, view->mapToGlobal(to), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(view, &move);
        };
        auto path = [&dialog] {
            QVector<int> out;
            for (const QJsonValue &c : dialog.state().value("path").toArray())
                out << c.toInt();
            return out;
        };
        // Le bouton du paquet (buttons), à côté du chrono
        QPushButton *restart = dialog.findChild<QPushButton *>("button:restart");
        QVERIFY(restart && restart->text() == "Recommencer" && !restart->isEnabled());
        QTest::mousePress(view, Qt::LeftButton, {}, at(solution[0]));
        for (int i = 1; i < 4; ++i)
            drag(at(solution[i]));
        QTest::mouseRelease(view, Qt::LeftButton, {}, at(solution[3]));
        QCOMPARE(path(), solution.mid(0, 4));
        QVERIFY(restart->isEnabled());
        restart->click();
        QVERIFY(path().isEmpty());
        QCOMPARE(dialog.findChild<QPushButton *>("button:restart"), restart); // mis à jour sur place
        QTest::mousePress(view, Qt::LeftButton, {}, at(solution[0]));
        for (int i = 1; i < solution.size(); ++i)
            drag(at(solution[i]));
        QTest::mouseRelease(view, Qt::LeftButton, {}, at(solution.last()));
        QCOMPARE(path(), solution);
        QVERIFY(dialog.state().value("solved").toBool());
        QVERIFY(!dialog.findChild<QPushButton *>("button:restart")->isEnabled());
        QVector<int> published;
        qint64 ms = 0;
        QVERIFY(hazeResult(*b.conv, today, &published, &ms));
        QCOMPARE(published, solution);
    }
};

int main(int argc, char *argv[])
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QLocale::setDefault(QLocale(QLocale::French, QLocale::France)); // les paquets écrivent dans la langue de l'appli
#ifdef Q_OS_WIN
    // Qt 5 sous Windows : QMessageBox::showEvent demande le menu système de la fenêtre à l'interface native de la
    // plateforme, absente en « offscreen » (pointeur nul, plantage ; cf. tst_mainwindow). Inutile ici.
    struct SkipMessageBoxShow : QObject
    {
        bool eventFilter(QObject *o, QEvent *e) override
        {
            return e->type() == QEvent::Show && qobject_cast<QMessageBox *>(o);
        }
    } skipShow;
    app.installEventFilter(&skipShow);
#endif
    TestConversation t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_conversation.moc"
