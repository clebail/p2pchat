#include "torservice.h"

#include <QElapsedTimer>
#include <QFile>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

// TorService avec un faux tor (script shell écrit par le test) : il lit son torrc (-f), écrit son cookie et le port
// de contrôle (celui du test, qui joue la connexion de contrôle de tor) et imite la progression. Rien ne part sur
// le réseau.
class TestTorService : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_home;
    QString m_fakeTor;
    const QString m_serviceId = QString(56, 'a');
    const QString m_onion = m_serviceId + ".onion";
    const QByteArray m_cookie = QByteArray(32, 'c');

    // Connexion de contrôle : commandes reçues, réponse à ADD_ONION (vide : réponse normale)
    QTcpServer m_control;
    QStringList m_commands;
    QByteArray m_addOnionReply;

    void setMode(const QByteArray &mode) { qputenv("FAKE_TOR_MODE", mode); }

    void onCommand(QTcpSocket *s, const QByteArray &line)
    {
        m_commands << QString::fromLatin1(line);
        if (line.startsWith("AUTHENTICATE ")) {
            s->write(line.mid(13) == m_cookie.toHex() ? "250 OK\r\n" : "515 Authentication failed\r\n");
        } else if (line.startsWith("ADD_ONION ")) {
            if (!m_addOnionReply.isEmpty())
                s->write(m_addOnionReply);
            else if (line.startsWith("ADD_ONION NEW:"))
                s->write("250-ServiceID=" + m_serviceId.toLatin1() + "\r\n250-PrivateKey=ED25519-V3:Tm91dmVsbGU=\r\n250 OK\r\n");
            else
                s->write("250-ServiceID=" + m_serviceId.toLatin1() + "\r\n250 OK\r\n");
        } else {
            s->write("510 Unrecognized command\r\n");
        }
    }

    // Lance le service et attend son issue (prêt ou échec)
    struct Run
    {
        std::unique_ptr<QSignalSpy> ready, failed, progress, keys;
    };
    Run start(TorService &tor)
    {
        Run r;
        r.ready = std::make_unique<QSignalSpy>(&tor, &TorService::ready);
        r.failed = std::make_unique<QSignalSpy>(&tor, &TorService::failed);
        r.progress = std::make_unique<QSignalSpy>(&tor, &TorService::progress);
        r.keys = std::make_unique<QSignalSpy>(&tor, &TorService::serviceKeyCreated);
        tor.start();
        return r;
    }

    QString addOnion() const
    {
        for (const QString &c : m_commands)
            if (c.startsWith("ADD_ONION "))
                return c;
        return {};
    }

private slots:
    void initTestCase()
    {
#ifdef Q_OS_WIN
        QSKIP("faux tor en script shell : Linux et macOS");
#endif
        QVERIFY(m_home.isValid());
        // Réglages isolés : le chemin de tor forcé (torPath) désigne le faux
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_home.filePath("config"));
        QCoreApplication::setOrganizationName("p2pchat-tests");
        QCoreApplication::setApplicationName("tst_torservice");

        QVERIFY(m_control.listen(QHostAddress::LocalHost));
        connect(&m_control, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = m_control.nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, this, [this, s] {
                    while (s->canReadLine())
                        onCommand(s, s->readLine().trimmed());
                });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });

        m_fakeTor = m_home.filePath("faux tor");
        QFile f(m_fakeTor);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral(
                    "#!/bin/sh\n"
                    "printf '%s\\n' \"$@\" > \"$(dirname \"$0\")/arguments\"\n"
                    "portfile=$(sed -n 's/^ControlPortWriteToFile \"\\(.*\\)\"$/\\1/p' \"$2\")\n"
                    "cookie=$(sed -n 's/^CookieAuthFile \"\\(.*\\)\"$/\\1/p' \"$2\")\n"
                    "case \"$FAKE_TOR_MODE\" in\n"
                    "  fail) echo 'Nov 26 12:00:00.000 [warn] Could not bind to 127.0.0.1:9050: Address already in use'; exit 1 ;;\n"
                    "esac\n"
                    "printf '%3' > \"$cookie\"\n"
                    "echo 'PORT=127.0.0.1:%2' > \"$portfile\"\n"
                    "echo 'Nov 26 12:00:00.000 [notice] Bootstrapped 0% (starting): Starting'\n"
                    "echo 'Nov 26 12:00:00.000 [notice] Bootstrapped 45% (requesting_descriptors): Asking for relay descriptors'\n"
                    "echo 'Nov 26 12:00:00.000 [notice] Bootstrapped 100% (done): Done'\n"
                    "echo 'Nov 26 12:00:00.000 [notice] Bootstrapped 100% (done): Done'\n" // répété : ignoré
                    "exec sleep 60\n")
                    .arg(m_control.serverPort())
                    .arg(QString::fromLatin1(m_cookie))
                    .toUtf8());
        f.close();
        QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QSettings().setValue("torPath", m_fakeTor);
        QCOMPARE(TorService::findExecutable(), m_fakeTor);
    }

    void init()
    {
        m_commands.clear();
        m_addOnionReply.clear();
    }

    void readyWithNewOnionService()
    {
        setMode("ok");
        const QString dataDir = m_home.filePath("données avec espaces/tor");
        TorService tor(dataDir, 4242);
        Run r = start(tor);
        QTRY_COMPARE(r.ready->count(), 1);
        QCOMPARE(r.ready->at(0).at(0).toString(), m_onion);
        QVERIFY(tor.isReady());
        QCOMPARE(tor.onionAddress(), m_onion);
        QCOMPARE(r.failed->count(), 0);

        // Service créé par la connexion de contrôle, après authentification par le cookie ; clé nouvelle : à garder
        QCOMPARE(m_commands.value(0), QString("AUTHENTICATE " + m_cookie.toHex()));
        QCOMPARE(addOnion(), QStringLiteral("ADD_ONION NEW:ED25519-V3 Port=%1,127.0.0.1:4242").arg(TorService::OnionPort));
        QCOMPARE(r.keys->count(), 1);
        QCOMPARE(r.keys->at(0).at(0).toByteArray(), QByteArray("ED25519-V3:Tm91dmVsbGU="));

        // Progression : lancement, puis les étapes de tor (une seule fois 100 %)
        QList<int> percents;
        for (const auto &args : std::as_const(*r.progress))
            percents << args.at(0).toInt();
        QCOMPARE(percents, QList<int>({0, 0, 45, 100}));
        QCOMPARE(r.progress->at(2).at(1).toString(), QString("Asking for relay descriptors"));

        // torrc : ports, contrôle, connexions sortantes limitées, chemins entre guillemets (espaces) ; aucune clé
        // de service onion écrite par tor
        QFile torrc(dataDir + "/torrc");
        QVERIFY(torrc.open(QIODevice::ReadOnly));
        const QString conf = QString::fromUtf8(torrc.readAll());
        QVERIFY(tor.socksPort() > 0);
        QVERIFY(conf.contains(QStringLiteral("SocksPort 127.0.0.1:%1\n").arg(tor.socksPort())));
        QVERIFY(conf.contains("ControlPort auto\n"));
        QVERIFY(conf.contains("CookieAuthentication 1\n"));
        QVERIFY(!conf.contains("HiddenService"));
        QVERIFY(conf.contains("ReachableAddresses accept *:443, accept *:80, reject *:*\n"));
        QVERIFY(conf.contains(QStringLiteral("DataDirectory \"%1\"\n").arg(QDir(dataDir).absolutePath())));
        QVERIFY(conf.contains(QStringLiteral("__OwningControllerProcess %1\n").arg(QCoreApplication::applicationPid())));
        // Configuration système ignorée : torrc par défaut vide
        QCOMPARE(QFileInfo(dataDir + "/torrc-defaults").size(), qint64(0));
        QFile args(m_home.filePath("arguments"));
        QVERIFY(args.open(QIODevice::ReadOnly));
        // macOS passe les arguments en forme décomposée (NFD, QFile::encodeName) : comparés en forme composée
        QCOMPARE(QString::fromUtf8(args.readAll())
                     .normalized(QString::NormalizationForm_C)
                     .split('\n', Qt::SkipEmptyParts),
                 QStringList({"-f", dataDir + "/torrc", "--defaults-torrc", dataDir + "/torrc-defaults"}));
        // Dossier de données réservé à l'utilisateur
        QCOMPARE(QFileInfo(dataDir).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());
    }

    void keptKeyIsGivenToTor()
    {
        setMode("ok");
        TorService tor(m_home.filePath("clé gardée"), 4242);
        tor.setServiceKey("ED25519-V3:R2FyZGVl");
        Run r = start(tor);
        QTRY_COMPARE(r.ready->count(), 1);
        QCOMPARE(addOnion(), QStringLiteral("ADD_ONION ED25519-V3:R2FyZGVl Port=%1,127.0.0.1:4242").arg(TorService::OnionPort));
        QCOMPARE(r.keys->count(), 0); // déjà gardée
    }

    void legacyKeyIsTakenOver()
    {
        setMode("ok");
        const QString dataDir = m_home.filePath("ancienne version");
        QVERIFY(QDir().mkpath(dataDir + "/hs"));
        QByteArray header("== ed25519v1-secret: type0 ==");
        header.append(QByteArray(32 - header.size(), '\0'));
        const QByteArray secret(64, 'k');
        {
            QFile f(dataDir + "/hs/hs_ed25519_secret_key");
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(header + secret);
            QFile h(dataDir + "/hs/hostname");
            QVERIFY(h.open(QIODevice::WriteOnly));
            h.write(m_onion.toLatin1() + "\n");
        }
        const QByteArray key = "ED25519-V3:" + secret.toBase64();
        QCOMPARE(TorService::legacyServiceKey(dataDir), key);

        TorService tor(dataDir, 4242);
        Run r = start(tor);
        QTRY_COMPARE(r.ready->count(), 1);
        QCOMPARE(addOnion(), QStringLiteral("ADD_ONION %1 Port=%2,127.0.0.1:4242").arg(QString::fromLatin1(key)).arg(TorService::OnionPort));
        QCOMPARE(r.keys->count(), 1); // à garder ailleurs : même adresse
        QCOMPARE(r.keys->at(0).at(0).toByteArray(), key);
        // Effacée seulement à la demande, une fois la clé gardée ailleurs ; jamais pour une autre clé
        QVERIFY(QFileInfo::exists(dataDir + "/hs"));
        TorService::removeLegacyKey(dataDir, "ED25519-V3:autre");
        QVERIFY(QFileInfo::exists(dataDir + "/hs"));
        TorService::removeLegacyKey(dataDir, key);
        QVERIFY(!QFileInfo::exists(dataDir + "/hs")); // plus de clé en clair
    }

    void stopsTorWhenDestroyed()
    {
        setMode("ok");
        auto tor = std::make_unique<TorService>(m_home.filePath("arrêt"), 4242);
        Run r = start(*tor);
        QTRY_COMPARE(r.ready->count(), 1);
        QElapsedTimer t;
        t.start();
        tor.reset(); // le faux tor dort 60 s : arrêté, pas attendu
        QVERIFY(t.elapsed() < 3000);
    }

    void exitReportsLastProblem()
    {
        setMode("fail");
        TorService tor(m_home.filePath("échec"), 4242);
        Run r = start(tor);
        QTRY_COMPARE(r.failed->count(), 1);
        QVERIFY2(r.failed->at(0).at(0).toString().contains("Could not bind to 127.0.0.1:9050"),
                 qPrintable(r.failed->at(0).at(0).toString()));
        QVERIFY(!tor.isReady());
        QTest::qWait(100);
        QCOMPARE(r.failed->count(), 1); // une seule fois
        QCOMPARE(r.ready->count(), 0);
    }

    void onionServiceRefused()
    {
        setMode("ok");
        m_addOnionReply = "512 Bad arguments to ADD_ONION\r\n";
        TorService tor(m_home.filePath("refus"), 4242);
        Run r = start(tor);
        QTRY_COMPARE(r.failed->count(), 1);
        QCOMPARE(r.failed->at(0).at(0).toString(), QString("tor a refusé le service onion : Bad arguments to ADD_ONION"));
        QCOMPARE(r.ready->count(), 0);
        QVERIFY(!tor.isReady());
    }
};

QTEST_GUILESS_MAIN(TestTorService)
#include "tst_torservice.moc"
