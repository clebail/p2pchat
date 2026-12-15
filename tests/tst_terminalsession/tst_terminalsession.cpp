#include "terminalclient.h"
#include "terminalframe.h"
#include "terminalsession.h"

#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <cstring>

// Console partagée de bout en bout, sans fenêtre : un vrai shell dans un pseudo-terminal chez l'hôte, et pour
// chaque « fenêtre de terminal » un faux terminal (P2PCHAT_TERMINAL) qui lance `<ce test> --terminal …`
// avec un scénario de frappes en entrée et garde ce qui s'affiche. Hôte et invité sont reliés directement.
class TestTerminalSession : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;

    // Scénario de frappes d'une fenêtre (script shell dont la sortie est tapée), puis ce qu'elle a affiché
    void setKeys(const QString &window, const QByteArray &script)
    {
        QFile f(m_dir.filePath(window + ".in"));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(script);
    }
    QString screen(const QString &window) const
    {
        QFile f(m_dir.filePath(window + ".txt"));
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    }

    struct Pair
    {
        std::unique_ptr<TerminalSession> host, guest;
        std::unique_ptr<QSignalSpy> hostEnded, guestEnded;
    };
    Pair startPair(bool control)
    {
        Pair p;
        p.host = std::make_unique<TerminalSession>(TerminalSession::Host, "sid-1", QString(56, 'b') + ".onion",
                                                   "Bob", control);
        p.guest = std::make_unique<TerminalSession>(TerminalSession::Guest, "sid-1", QString(56, 'a') + ".onion",
                                                    "Alice", control);
        connect(p.host.get(), &TerminalSession::sendToPeer, p.guest.get(), &TerminalSession::handlePeerMessage);
        connect(p.guest.get(), &TerminalSession::sendToPeer, p.host.get(), &TerminalSession::handlePeerMessage);
        p.hostEnded = std::make_unique<QSignalSpy>(p.host.get(), &TerminalSession::finished);
        p.guestEnded = std::make_unique<QSignalSpy>(p.guest.get(), &TerminalSession::finished);
        QString error;
        if (!p.host->start(&error) || !p.guest->start(&error))
            qWarning() << "démarrage impossible :" << error;
        return p;
    }

private slots:
    // Trames du socket local : relues telles qu'écrites, même arrivées par morceaux ; une longueur démesurée fait
    // abandonner le flux (la console ne garde pas en mémoire ce qu'on lui annonce)
    void localFramesRoundTrip()
    {
        const std::string data("ls -l\r\0é", 10);
        std::string stream = TerminalFrame::encode('D', data) + TerminalFrame::encode('E', "fin");
        QCOMPARE(stream.size(), size_t(5 + data.size() + 5 + 3));
        std::string in;
        char type = 0;
        std::string payload;
        bool bad = false;
        QList<QPair<char, std::string>> got;
        for (const char c : stream) { // un octet à la fois
            in += c;
            while (TerminalFrame::next(in, type, payload, bad))
                got.append({type, payload});
            QVERIFY(!bad);
        }
        QCOMPARE(got.size(), 2);
        QCOMPARE(got[0].first, 'D');
        QVERIFY(got[0].second == data);
        QCOMPARE(got[1].first, 'E');
        QVERIFY(got[1].second == "fin");
        QVERIFY(in.empty());

        QVERIFY(TerminalFrame::next(in = TerminalFrame::encode('T', ""), type, payload, bad)); // contenu vide
        QVERIFY(payload.empty() && in.empty());
        in = std::string("D\x00\x10\x00\x01", 5); // 1 Mo + 1 annoncé
        QVERIFY(!TerminalFrame::next(in, type, payload, bad));
        QVERIFY(bad);
        in = std::string("D\x00\x10\x00\x00", 5); // 1 Mo pile : on attend la suite
        QVERIFY(!TerminalFrame::next(in, type, payload, bad));
        QVERIFY(!bad);
    }

    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        const QString terminal = m_dir.filePath("faux-terminal");
        QFile f(terminal);
        QVERIFY(f.open(QIODevice::WriteOnly));
        // Appelé comme un terminal : « -e <programme> --terminal <socket> <titre> <langue> »
        f.write("#!/bin/sh\n"
                "shift\n"
                "case \"$4\" in\n"
                "  *partagée*) w=hote ;;\n"
                "  *) w=invite ;;\n"
                "esac\n"
                "sh \"$FAKE_DIR/$w.in\" | \"$@\" > \"$FAKE_DIR/$w.txt\" 2>&1\n");
        f.close();
        QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        qputenv("P2PCHAT_TERMINAL", terminal.toUtf8());
        qputenv("FAKE_DIR", m_dir.path().toUtf8());
        qputenv("SHELL", "/bin/sh"); // le même partout, sans configuration de l'utilisateur
    }

    void commandsRunAndAreMirrored()
    {
        // L'hôte tape une commande ; l'invité, sans le contrôle, aussi : la sienne est ignorée
        setKeys("hote", "sleep 1; printf 'echo marqueur-$((40+2))\\n'; sleep 8\n");
        setKeys("invite", "sleep 2; printf 'echo intrus-$((1+1))\\n'; sleep 3; printf 'echo invite-$((6*7))\\n'; sleep 4\n");
        Pair p = startPair(false);
        QTRY_VERIFY_WITH_TIMEOUT(screen("hote").contains("marqueur-42"), 10000); // exécutée par le shell
        QTRY_VERIFY_WITH_TIMEOUT(screen("invite").contains("marqueur-42"), 10000); // et montrée à l'invité
        QTest::qWait(1500);
        QVERIFY2(!screen("hote").contains("intrus"), qPrintable(screen("hote")));

        // Le contrôle donné : ses frappes arrivent dans le shell
        p.host->setControl(true);
        QTRY_VERIFY(p.guest->control());
        QTRY_VERIFY_WITH_TIMEOUT(screen("hote").contains("invite-42"), 10000);
        QTRY_VERIFY(screen("invite").contains("invite-42"));
        QVERIFY(!screen("hote").contains("intrus-2"));

        p.host->end("vous avez arrêté le partage");
        QCOMPARE(p.hostEnded->count(), 1);
        QTRY_COMPARE(p.guestEnded->count(), 1);
        QVERIFY(p.host->isEnded() && p.guest->isEnded());
    }

    // La main retirée en cours de session : les frappes suivantes de l'invité n'arrivent plus au shell, et il ne
    // peut ni se la redonner (term-ctl) ni passer outre (term-data envoyé quand même)
    void controlRevokedMidSession()
    {
        setKeys("hote", "sleep 12\n");
        setKeys("invite", "sleep 1; printf 'echo avant-$((1+1))\\n'; sleep 3; printf 'echo apres-$((2+2))\\n'; sleep 6\n");
        Pair p = startPair(true);
        QTRY_VERIFY_WITH_TIMEOUT(screen("hote").contains("avant-2"), 10000);

        p.host->setControl(false);
        QTRY_VERIFY(!p.guest->control());
        p.host->handlePeerMessage({{"t", "term-ctl"}, {"sid", "sid-1"}, {"ctl", true}}); // l'invité se la redonne
        QVERIFY(!p.host->control());
        const QByteArray forced = QByteArray("echo force-$((3+3))\n").toBase64(QByteArray::Base64UrlEncoding);
        p.host->handlePeerMessage({{"t", "term-data"}, {"sid", "sid-1"}, {"d", QString::fromLatin1(forced)}});
        QTest::qWait(4500); // l'invité a tapé sa seconde commande
        QVERIFY2(!screen("hote").contains("apres-4"), qPrintable(screen("hote")));
        QVERIFY2(!screen("hote").contains("force-6"), qPrintable(screen("hote")));
        p.host->end("vous avez arrêté le partage");
    }

    // L'hôte arrête le partage pendant une commande de l'invité : elle ne va pas à son terme
    void endingTheSessionStopsTheRunningCommand()
    {
        const QString marker = m_dir.filePath("apres-fin");
        QFile::remove(marker);
        setKeys("hote", "sleep 10\n");
        setKeys("invite", "sleep 1; printf 'sleep 3; touch \"$FAKE_DIR/apres-fin\"; echo fini-$((5+5))\\n'; sleep 8\n");
        Pair p = startPair(true);
        QTRY_VERIFY_WITH_TIMEOUT(screen("hote").contains("apres-fin"), 10000); // commande lancée
        p.host->end("vous avez arrêté le partage");
        QTRY_COMPARE(p.guestEnded->count(), 1);
        QTest::qWait(4500); // la commande aurait fini
        QVERIFY(!screen("hote").contains("fini-10"));
        QVERIFY(!QFile::exists(marker)); // dans le dossier du test (le shell part du dossier personnel)
    }

    void shellExitEndsTheSession()
    {
        setKeys("hote", "sleep 1; printf 'exit\\n'; sleep 5\n");
        setKeys("invite", "sleep 6\n");
        Pair p = startPair(false);
        QTRY_COMPARE_WITH_TIMEOUT(p.hostEnded->count(), 1, 10000);
        QCOMPARE(p.hostEnded->at(0).at(0).toString(), QString("le shell s'est terminé"));
        QTRY_COMPARE(p.guestEnded->count(), 1); // l'invité est prévenu
        QTest::qWait(200);
        QCOMPARE(p.hostEnded->count(), 1); // une seule fois
    }
};

int main(int argc, char *argv[])
{
    // Rôle de fenêtre de console, comme l'application : `--terminal <socket> [titre] [langue]`
    if (argc >= 3 && std::strcmp(argv[1], "--terminal") == 0)
        return runTerminalClient(argv[2], argc >= 4 ? argv[3] : nullptr, argc >= 5 ? argv[4] : nullptr);
    QCoreApplication app(argc, argv);
    TestTerminalSession test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_terminalsession.moc"
