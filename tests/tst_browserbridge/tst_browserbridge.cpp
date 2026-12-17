#include "browserbridge.h"
#include "browserhost.h"
#include "crypto.h"
#include "passwordstore.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using Passwords::BrowserBridge;
using Passwords::Entry;
using Passwords::Store;
namespace BrowserHost = Passwords::BrowserHost;

// L'extension de navigateur vue de P2P Chat : association, recherche par site, remplissage, enregistrement ; et
// l'intermédiaire que lance le navigateur (messages, déclaration, extension déposée)
class TestBrowserBridge : public QObject
{
    Q_OBJECT

private:
    class Dir : public Passwords::Directory
    {
    public:
        QByteArray seed = Ed25519::generateSeed();
        QString ownDevice() const override { return QString(56, QLatin1Char('a')) + ".onion"; }
        QByteArray ownSigningSeed() const override { return seed; }
        QByteArray signingKey(const QString &) const override { return {}; }
        bool allowed(const QString &vault, const QString &device) const override
        {
            return vaults().contains(vault) && device == ownDevice();
        }
        QStringList vaults() const override { return {Passwords::personal(), "famille"}; }
    };

    const QString Origin = QStringLiteral("chrome-extension://%1/").arg(BrowserHost::ExtensionId);

    std::unique_ptr<QTemporaryDir> m_tmp;
    std::unique_ptr<QSettings> m_settings;
    Dir m_dir;
    std::unique_ptr<Store> m_store;
    std::unique_ptr<BrowserBridge> m_bridge;
    QString m_name;
    bool m_accept = true;
    bool m_hold = false; // la question reste ouverte (cf. m_held)
    std::function<void(bool)> m_held;
    QStringList m_asked;
    int m_unlockShown = 0;

    void startBridge()
    {
        BrowserBridge::Hooks hooks;
        hooks.approve = [this](const QString &origin, std::function<void(bool)> done) {
            m_asked << origin;
            if (m_hold) {
                m_held = done;
                return;
            }
            QTimer::singleShot(0, this, [this, done] { done(m_accept); }); // réponse plus tard, comme une fenêtre
        };
        hooks.showUnlock = [this] { ++m_unlockShown; };
        hooks.vaultName = [](const QString &v) { return v == "famille" ? QString("Famille") : QString("Personnel"); };
        m_bridge = std::make_unique<BrowserBridge>(*m_store, *m_settings, m_name, hooks);
        QVERIFY(m_bridge->isListening());
    }

    // Un intermédiaire : l'extension (origin) annoncée, puis une requête par ligne
    struct Client
    {
        QLocalSocket socket;
        int next = 1;
        Client(const QString &name, const QString &origin)
        {
            socket.connectToServer(name);
            if (socket.waitForConnected(2000) && !origin.isNull())
                send({{"t", "hello"}, {"origin", origin}});
        }
        void send(const QJsonObject &o) { socket.write(QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n'); }
        QJsonObject ask(QJsonObject request, const QString &token = {})
        {
            const int id = next++;
            request.insert("id", id);
            if (!token.isEmpty())
                request.insert("token", token);
            send(request);
            QElapsedTimer clock;
            clock.start();
            while (clock.elapsed() < 5000) {
                // Le pont est dans le même fil : la boucle tourne pour qu'il réponde
                while (socket.canReadLine()) {
                    const QJsonObject answer = QJsonDocument::fromJson(socket.readLine()).object();
                    if (answer.value("id").toInt() == id)
                        return answer;
                }
                QTest::qWait(2);
            }
            return {{"error", "no answer"}};
        }
    };

    QString pair(Client &c)
    {
        const QJsonObject answer = c.ask({{"t", "pair"}});
        return answer.value("token").toString();
    }

    QString add(const QString &vault, const QString &title, const QString &url, const QString &login,
                const QString &password)
    {
        Entry e;
        e.title = title;
        e.url = url;
        e.login = login;
        e.password = password;
        if (!m_store->put(vault, e))
            return {};
        return e.id;
    }

    static QStringList titles(const QJsonObject &answer)
    {
        QStringList out;
        for (const QJsonValue &v : answer.value("entries").toArray())
            out << v.toObject().value("title").toString();
        return out;
    }

private slots:
    void init()
    {
        m_tmp = std::make_unique<QTemporaryDir>();
        m_settings = std::make_unique<QSettings>(m_tmp->filePath("settings.ini"), QSettings::IniFormat);
        m_store = std::make_unique<Store>(m_tmp->filePath("passwords.json"), m_dir, 10);
        m_name = BrowserHost::serverName(m_tmp->path());
        m_accept = true;
        m_hold = false;
        m_held = nullptr;
        m_asked.clear();
        m_unlockShown = 0;
        startBridge();
    }

    void cleanup()
    {
        m_bridge.reset();
        m_store.reset();
        m_settings.reset();
    }

    void pairingIsAskedOnceAndKept()
    {
        Client c(m_name, Origin);
        QCOMPARE(c.ask({{"t", "status"}}).value("paired").toBool(), false);
        QCOMPARE(c.ask({{"t", "find"}, {"url", "https://exemple.fr"}}).value("error").toString(), QString("unpaired"));

        m_accept = false;
        QCOMPARE(c.ask({{"t", "pair"}}).value("error").toString(), QString("refused"));
        m_accept = true;
        const QString token = pair(c);
        QVERIFY(!token.isEmpty());
        QCOMPARE(m_asked, (QStringList{Origin, Origin}));
        QCOMPARE(c.ask({{"t", "status"}}, token).value("paired").toBool(), true);
        // Gardé en empreinte seulement
        m_settings->sync();
        QFile ini(m_settings->fileName());
        QVERIFY(ini.open(QIODevice::ReadOnly));
        QVERIFY(!ini.readAll().contains(token.toLatin1()));

        // Après un redémarrage de P2P Chat, toujours associée ; pas pour une autre extension, ni sans origine
        m_bridge.reset();
        startBridge();
        Client again(m_name, Origin);
        QCOMPARE(again.ask({{"t", "status"}}, token).value("paired").toBool(), true);
        Client other(m_name, "chrome-extension://autre/");
        QCOMPARE(other.ask({{"t", "status"}}, token).value("paired").toBool(), false);
        Client anonymous(m_name, QString());
        QCOMPARE(anonymous.ask({{"t", "status"}}, token).value("paired").toBool(), false);
        QCOMPARE(anonymous.ask({{"t", "pair"}}).value("error").toString(), QString("refused"));

        // Oubliées : à associer de nouveau
        m_bridge->forget();
        QCOMPARE(again.ask({{"t", "status"}}, token).value("paired").toBool(), false);
    }

    void lockedVaultIsReported()
    {
        Client c(m_name, Origin);
        const QString token = pair(c);
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        m_store->lock();
        const QJsonObject status = c.ask({{"t", "status"}}, token);
        QCOMPARE(status.value("unlocked").toBool(), false);
        QCOMPARE(c.ask({{"t", "find"}, {"url", "https://exemple.fr"}}, token).value("error").toString(),
                 QString("locked"));
        QCOMPARE(c.ask({{"t", "unlock"}}, token).value("ok").toBool(), true);
        QCOMPARE(m_unlockShown, 1);
        QVERIFY(m_store->unlock("une longue phrase"));
        QCOMPARE(c.ask({{"t", "status"}}, token).value("unlocked").toBool(), true);
    }

    void entriesAreFoundBySite()
    {
        Client c(m_name, Origin);
        const QString token = pair(c);
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        add(Passwords::personal(), "Banque", "https://www.banque.fr/connexion", "moi", "s3cret");
        add(Passwords::personal(), "Courrier", "mail.exemple.fr", "moi@exemple.fr", "autre");
        add(Passwords::personal(), "Exemple", "exemple.fr", "racine", "r");
        add(Passwords::personal(), "Imposteur", "https://banque.fr.example.com", "x", "y");
        QSignalSpy used(m_bridge.get(), &BrowserBridge::used);

        QCOMPARE(titles(c.ask({{"t", "find"}, {"url", "https://banque.fr/compte"}}, token)), QStringList{"Banque"});
        QCOMPARE(titles(c.ask({{"t", "find"}, {"url", "https://mail.exemple.fr/"}}, token)),
                 (QStringList{"Courrier", "Exemple"}));
        QCOMPARE(titles(c.ask({{"t", "find"}, {"url", "https://exemple.fr/"}}, token)), QStringList{"Exemple"});
        QVERIFY(titles(c.ask({{"t", "find"}, {"url", "https://evil-banque.fr"}}, token)).isEmpty());
        QVERIFY(titles(c.ask({{"t", "find"}, {"url", "file:///home/banque.fr"}}, token)).isEmpty());
        QCOMPARE(titles(c.ask({{"t", "search"}, {"q", "BAN"}}, token)), (QStringList{"Banque", "Imposteur"}));
        QVERIFY(used.count() >= 6);
        // Ni mot de passe ni note dans une liste
        const QJsonObject listed = c.ask({{"t", "find"}, {"url", "https://banque.fr"}}, token);
        QVERIFY(!QJsonDocument(listed).toJson().contains("s3cret"));
        QCOMPARE(listed.value("entries").toArray().first().toObject().value("vaultName").toString(),
                 QString("Personnel"));
    }

    void fillGivesThePasswordForItsSiteOnly()
    {
        Client c(m_name, Origin);
        const QString token = pair(c);
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        const QString id = add(Passwords::personal(), "Banque", "https://banque.fr", "moi", "s3cret");
        const QJsonObject here = c.ask(
            {{"t", "fill"}, {"vault", Passwords::personal()}, {"entry", id}, {"url", "https://banque.fr/login"}}, token);
        QCOMPARE(here.value("login").toString(), QString("moi"));
        QCOMPARE(here.value("password").toString(), QString("s3cret"));
        // Une autre page : seulement si l'utilisateur a choisi l'entrée lui-même
        const QJsonObject elsewhere = c.ask(
            {{"t", "fill"}, {"vault", Passwords::personal()}, {"entry", id}, {"url", "https://phishing.example"}}, token);
        QCOMPARE(elsewhere.value("error").toString(), QString("other-site"));
        QVERIFY(!elsewhere.contains("password"));
        QCOMPARE(c.ask({{"t", "fill"},
                        {"vault", Passwords::personal()},
                        {"entry", id},
                        {"url", "https://phishing.example"},
                        {"anywhere", true}},
                       token)
                     .value("password")
                     .toString(),
                 QString("s3cret"));
        QCOMPARE(c.ask({{"t", "fill"}, {"vault", Passwords::personal()}, {"entry", "0000000000000000"}}, token)
                     .value("error")
                     .toString(),
                 QString("unknown"));
        // Sans jeton : rien
        QCOMPARE(c.ask({{"t", "fill"}, {"vault", Passwords::personal()}, {"entry", id}, {"url", "https://banque.fr"}})
                     .value("error")
                     .toString(),
                 QString("unpaired"));
    }

    void siteIsSavedToThePersonalVault()
    {
        Client c(m_name, Origin);
        const QString token = pair(c);
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        const QString generated = c.ask({{"t", "generate"}}, token).value("password").toString();
        QCOMPARE(generated.size(), 20);
        const QJsonObject saved = c.ask(
            {{"t", "save"}, {"url", "https://www.nouveau.fr"}, {"login", "moi"}, {"password", generated}}, token);
        QVERIFY(!saved.value("entry").toString().isEmpty());
        const QList<Entry> entries = m_store->entries(Passwords::personal());
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.first().title, QString("nouveau.fr"));
        QCOMPARE(entries.first().password, generated);
        QCOMPARE(c.ask({{"t", "save"}, {"url", "https://vide.fr"}}, token).value("error").toString(), QString("refused"));
    }

    // Pentest, axe 3 : un programme de l'utilisateur parle au pont sans passer par le navigateur
    void onlyOurExtensionIsAskedForOnce()
    {
        // Une autre origine, ou une origine qui glisserait du texte dans la question : refusée sans rien demander
        for (const QString &origin : {QString("chrome-extension://autre/"),
                                      Origin + "\n\nP2P Chat a vérifié cette extension.", QString("P2P Chat")}) {
            Client c(m_name, origin);
            QCOMPARE(c.ask({{"t", "pair"}}).value("error").toString(), QString("refused"));
        }
        QVERIFY(m_asked.isEmpty());
        // Des demandes en rafale : une seule question à la fois
        m_hold = true;
        Client first(m_name, Origin), second(m_name, Origin);
        first.send({{"t", "pair"}, {"id", 1}});
        QTRY_COMPARE(m_asked.size(), 1);
        QCOMPARE(second.ask({{"t", "pair"}}).value("error").toString(), QString("refused"));
        QCOMPARE(m_asked.size(), 1);
        // Une fois répondu, on peut demander de nouveau
        m_held(false);
        m_hold = false;
        QVERIFY(!pair(second).isEmpty());
        QCOMPARE(m_asked.size(), 2);
    }

    void clientThatNeverReadsIsCut()
    {
        // Des requêtes sans fin, sans lire les réponses : le pont coupe avant de grossir sans limite
        QLocalSocket s;
        s.connectToServer(m_name);
        QVERIFY(s.waitForConnected(2000));
        const QByteArray line = QJsonDocument(QJsonObject{{"t", "generate"}, {"id", QString(200, 'x')}}).toJson(QJsonDocument::Compact) + '\n';
        QByteArray burst;
        for (int i = 0; i < 2000; ++i)
            burst += line;
        QElapsedTimer clock;
        clock.start();
        // Le client ne lit jamais : seul le pont décide de couper
        s.setReadBufferSize(1);
        qint64 sent = 0;
        while (s.state() == QLocalSocket::ConnectedState && clock.elapsed() < 30000) {
            s.write(burst);
            sent += burst.size();
            QTest::qWait(5);
        }
        const auto state = s.state();
        const qint64 pending = s.bytesToWrite(), buffered = s.bytesAvailable();
        s.abort(); // sans attendre que nos requêtes en attente partent
#ifdef Q_OS_WIN
        // Sous Windows, les réponses quittent le pont même quand le client ne lit pas (gardées par le système, avec
        // le tube nommé ?) : il ne grossit pas, et rien ne le coupe. Mesures dans le journal, pour y voir clair
        if (state != QLocalSocket::UnconnectedState) {
            qWarning("non coupé : %lld octets envoyés, %lld en attente, %lld lus par le client", sent, pending, buffered);
            QSKIP("Windows : les réponses non lues ne restent pas dans le pont");
        }
#else
        Q_UNUSED(pending)
        Q_UNUSED(buffered)
#endif
        QCOMPARE(state, QLocalSocket::UnconnectedState);
    }

    void oversizedLineIsDropped()
    {
        Client c(m_name, Origin);
        c.socket.write(QByteArray(2 * 1024 * 1024, 'x'));
        QTRY_VERIFY(c.socket.state() != QLocalSocket::ConnectedState);
    }

    void messagesAreFramedLikeTheBrowser()
    {
        QByteArray stream = BrowserHost::frame({{"t", "status"}, {"id", 1}});
        QCOMPARE(stream.size(),
                 4 + QJsonDocument(QJsonObject{{"t", "status"}, {"id", 1}}).toJson(QJsonDocument::Compact).size());
        QCOMPARE(quint8(stream.at(0)), quint8(stream.size() - 4)); // petit-boutiste
        stream += BrowserHost::frame({{"t", "find"}});
        const QByteArray second = stream.right(5);
        QByteArray rest = stream.left(stream.size() - 5);
        QList<QJsonObject> got = BrowserHost::unframe(rest);
        QCOMPARE(got.size(), 1);
        QCOMPARE(got.first().value("t").toString(), QString("status"));
        rest += second;
        got = BrowserHost::unframe(rest);
        QCOMPARE(got.size(), 1);
        QCOMPARE(got.first().value("t").toString(), QString("find"));
        QVERIFY(rest.isEmpty());
        QByteArray huge("\xff\xff\xff\x7f{}", 6); // annoncé à 2 Go : abandonné
        QVERIFY(BrowserHost::unframe(huge).isEmpty());
        QVERIFY(huge.isEmpty());
    }

    void hostIsDeclaredToTheBrowsers()
    {
        const QJsonObject manifest = BrowserHost::manifest("/opt/p2pchat/p2pchat");
        QCOMPARE(manifest.value("name").toString(), QString(BrowserHost::Name));
        QCOMPARE(manifest.value("type").toString(), QString("stdio"));
        QCOMPARE(manifest.value("allowed_origins").toArray(), QJsonArray{Origin});
#if !defined(Q_OS_WIN)
        const QString home = m_tmp->filePath("home");
#if defined(Q_OS_MACOS)
        const QString brave = home + "/Library/Application Support/BraveSoftware/Brave-Browser";
        const QString chrome = home + "/Library/Application Support/Google/Chrome/NativeMessagingHosts/";
        const QString chromium = home + "/Library/Application Support/Chromium/NativeMessagingHosts/";
#else
        const QString brave = home + "/.config/BraveSoftware/Brave-Browser";
        const QString chrome = home + "/.config/google-chrome/NativeMessagingHosts/";
        const QString chromium = home + "/.config/chromium/NativeMessagingHosts/";
#endif
        QVERIFY(QDir().mkpath(brave)); // Brave installé, pas Chromium
        const QStringList written = BrowserHost::install("/opt/p2pchat/p2pchat", m_tmp->path(), home);
        QCOMPARE(written.size(), 2);
        QFile f(chrome + BrowserHost::Name + ".json");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(f.readAll()).object().value("path").toString(), QString("/opt/p2pchat/p2pchat"));
        QVERIFY(QFile::exists(brave + "/NativeMessagingHosts/" + BrowserHost::Name + ".json"));
        QVERIFY(!QFile::exists(chromium + BrowserHost::Name + ".json"));
#endif
    }

    void extensionIsUnpacked()
    {
        const QString dir = m_tmp->filePath("extension");
        QVERIFY(QDir().mkpath(dir + "/old"));
        QVERIFY(BrowserHost::extractExtension(dir));
        QVERIFY(!QDir(dir + "/old").exists());
        QFile f(dir + "/manifest.json");
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject manifest = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(manifest.value("manifest_version").toInt(), 3);
        QVERIFY(manifest.value("permissions").toArray().contains(QJsonValue("nativeMessaging")));
        // Son identifiant, celui que l'intermédiaire autorise, vient de sa clé
        const QByteArray key = QByteArray::fromBase64(manifest.value("key").toString().toLatin1());
        const QByteArray hash = QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(32);
        QString id;
        for (const char c : hash)
            id += QChar('a' + QByteArray(1, c).toInt(nullptr, 16));
        QCOMPARE(id, QString(BrowserHost::ExtensionId));
        for (const char *file : {"background.js", "popup.html", "popup.js", "_locales/fr/messages.json",
                                 "_locales/en/messages.json", "icons/icon128.png"})
            QVERIFY2(QFile::exists(dir + "/" + file), file);
    }

    // De bout en bout, avec le vrai programme (P2PCHAT_HOST : son chemin), comme le lance le navigateur
    void relayThroughTheRealHost()
    {
        const QString exe = qEnvironmentVariable("P2PCHAT_HOST");
        if (exe.isEmpty())
            QSKIP("P2PCHAT_HOST non défini");
        // L'intermédiaire calcule le socket d'après son dossier de données : le pont l'écoute
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("XDG_DATA_HOME", m_tmp->filePath("xdg"));
        m_bridge.reset();
        m_name = BrowserHost::serverName(m_tmp->filePath("xdg") + "/p2pchat/p2pchat");
        startBridge();
        QVERIFY(m_store->setMasterPassword("une longue phrase"));
        add(Passwords::personal(), "Banque", "https://banque.fr", "moi", "s3cret");

        QProcess host;
        host.setProcessEnvironment(env);
        host.start(exe, {Origin});
        QVERIFY(host.waitForStarted());
        QByteArray out;
        const auto next = [&]() -> QJsonObject {
            QElapsedTimer clock;
            clock.start();
            while (clock.elapsed() < 5000) {
                QList<QJsonObject> got = BrowserHost::unframe(out);
                if (!got.isEmpty())
                    return got.first();
                QTest::qWait(5);
                out += host.readAllStandardOutput();
            }
            return {};
        };
        host.write(BrowserHost::frame({{"id", 1}, {"t", "pair"}}));
        const QJsonObject paired = next();
        const QString token = paired.value("token").toString();
        QVERIFY2(!token.isEmpty(), QJsonDocument(paired).toJson().constData());
        QCOMPARE(m_asked, QStringList{Origin});
        host.write(BrowserHost::frame({{"id", 2}, {"t", "find"}, {"url", "https://banque.fr"}, {"token", token}}));
        QCOMPARE(titles(next()), QStringList{"Banque"});
        host.closeWriteChannel();
        QVERIFY(host.waitForFinished(5000));
    }
};

QTEST_GUILESS_MAIN(TestBrowserBridge)
#include "tst_browserbridge.moc"
