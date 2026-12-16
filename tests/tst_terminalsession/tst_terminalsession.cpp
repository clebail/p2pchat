#include "terminalclient.h"
#include "terminalframe.h"
#include "terminalsession.h"

#include <QFile>
#include <QJsonObject>
#include <QLocalSocket>
#include <QRegularExpression>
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

    static QJsonObject data(const QByteArray &bytes, double offset = -1)
    {
        QJsonObject o{{"t", "term-data"}, {"sid", "sid-1"},
                      {"d", QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding))}};
        if (offset >= 0)
            o["o"] = offset;
        return o;
    }
    static qint64 shown(const QJsonObject &o)
    {
        return QByteArray::fromBase64(o.value("d").toString().toLatin1(), QByteArray::Base64UrlEncoding).size();
    }
    static std::unique_ptr<TerminalSession> alone(TerminalSession::Role role, bool control)
    {
        return std::make_unique<TerminalSession>(role, "sid-1", QString(56, 'm') + ".onion", "Mallory", control);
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
                // Fenêtre jouée par le test lui-même : il lui faut seulement l'adresse du socket
                "if [ -e \"$FAKE_DIR/$w.manual\" ]; then\n"
                "  printf %s \"$3\" > \"$FAKE_DIR/$w.tmp\"; mv \"$FAKE_DIR/$w.tmp\" \"$FAKE_DIR/$w.sock\"; exit\n"
                "fi\n"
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

    // ---------------------------------------------------------------- Autre membre malveillant

    // L'invité redemande sans cesse tout l'affichage : quelques octets de sa part n'en mettent pas un mégaoctet en file
    void replayRequestsDoNotPileUp()
    {
        setKeys("hote", "sleep 1; printf 'seq 1 120000; echo fin-$((40+2))\\n'; sleep 20\n");
        auto host = alone(TerminalSession::Host, false);
        qint64 queued = 0; // rien ne part : il ne lit pas
        connect(host.get(), &TerminalSession::sendToPeer, this, [&](const QJsonObject &o) { queued += shown(o); });
        QString error;
        QVERIFY2(host->start(&error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(screen("hote").contains("fin-42"), 15000);
        queued = 0;
        host->setBacklogProbe([&] { return queued; });
        for (int i = 0; i < 100; ++i)
            host->handlePeerMessage({{"t", "term-resume"}, {"sid", "sid-1"}, {"o", 0}});
        QTest::qWait(500);
        QVERIFY2(queued < 1024 * 1024, qPrintable(QStringLiteral("%1 octets en file").arg(queued)));
        // Dès qu'il lit, la suite lui parvient
        const qint64 before = queued;
        host->setBacklogProbe([] { return qint64(0); });
        QTRY_VERIFY(queued > before);
        host->end("fin");
    }

    // L'invité ne lit plus rien : la console de l'hôte continue
    void stalledGuestDoesNotFreezeTheHost()
    {
        setKeys("hote", "sleep 1; printf 'seq 1 60000; echo fin-$((40+2))\\n'; sleep 40\n");
        auto host = alone(TerminalSession::Host, false);
        host->setBacklogProbe([] { return qint64(100) * 1024 * 1024; });
        QString error;
        QVERIFY2(host->start(&error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(screen("hote").contains("fin-42"), 25000);
        host->end("fin");
    }

    // L'invité annonce une fenêtre minuscule : l'écran de l'hôte reste utilisable
    void tinyGuestWindowIsNotFollowed()
    {
        setKeys("hote", "sleep 2; printf 'echo taille $(stty size) fin\\n'; sleep 10\n");
        auto host = alone(TerminalSession::Host, false);
        QString error;
        QVERIFY2(host->start(&error), qPrintable(error));
        host->handlePeerMessage({{"t", "term-resize"}, {"sid", "sid-1"}, {"c", 1}, {"r", 1}});
        const QRegularExpression re("taille (\\d+) (\\d+) fin");
        QTRY_VERIFY_WITH_TIMEOUT(re.match(screen("hote").remove('\r').remove('\n')).hasMatch(), 10000);
        const auto m = re.match(screen("hote").remove('\r').remove('\n'));
        QVERIFY2(m.captured(1).toInt() >= 10 && m.captured(2).toInt() >= 40, qPrintable(m.captured(0)));
        host->end("fin");
    }

    // La main retirée, ce que l'invité avait tapé d'avance, pas encore lu par le shell, n'est plus exécuté
    void queuedKeysAreDroppedWithControl_data()
    {
        QTest::addColumn<int>("lines"); // avant la commande
        QTest::newRow("gardées par le pseudo-terminal") << 0;
        QTest::newRow("gardées par P2P Chat") << 150000;
    }
    void queuedKeysAreDroppedWithControl()
    {
        QFETCH(int, lines);
        setKeys("hote", "sleep 1; printf 'sleep 4\\n'; sleep 15\n");
        auto host = alone(TerminalSession::Host, true);
        QString error;
        QVERIFY2(host->start(&error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(screen("hote").contains("sleep 4"), 10000);
        QTest::qWait(300);
        for (int i = 0; i < lines; i += 15000)
            host->handlePeerMessage(data(QByteArray(":\n").repeated(15000)));
        host->handlePeerMessage(data("echo intrus-$((1+1))\n"));
        QTest::qWait(300);
        host->setControl(false);
        QTest::qWait(8000);
        QVERIFY(!screen("hote").contains("intrus-2"));
        host->end("fin");
    }

    // L'hôte choisit ce qui s'affiche chez l'invité, pas ce que fait son terminal : presse-papiers, fichiers,
    // notifications, protocoles propres à un terminal. Couleurs, titres et texte passent.
    void hostileDisplayIsFiltered()
    {
        setKeys("invite", "sleep 15\n");
        auto guest = alone(TerminalSession::Guest, false);
        QString error;
        QVERIFY2(guest->start(&error), qPrintable(error));
        const QByteArray stream =
            "\033[1;31mrouge\033[0m \u00e9t\u00e9 \u201dguillemets\u201d\r\n"
            "\033]0;titre permis\007\033]11;#102030\033\\"
            "\033]8;;https://exemple.org/\033\\lien\033]8;;\033\\"
            "\033]8;;file:///etc/passwd\007piege\033]8;;\007"
            "\033]52;c;Y3VybCBtYWw=\007"
            "\033\n]52;c;Y3VybCBtYWw=\007"      // contrôle au milieu de l'introducteur
            "\033\033]52;c;Y3VybCBtYWw=\033\\" // échappement doublé
            "\302\23552;c;Y3VybCBtYWw=\302\234" // introducteur sur 8 bits (U+009D)
            "\033[1\033]52;c;Y3VybCBtYWw=\007"  // dans une autre séquence
            "\033Ptmux;\033\033]52;c;Y3VybCBtYWw=\007\033\\"
            "\033_Gf=100,t=f;L2V0Yy9wYXNzd2Q=\033\\" // image lue dans un fichier (kitty)
            "\033]1337;File=inline=0:Y3VybCBtYWw=\007"
            "\033]777;notify;P2P Chat;Y3VybCBtYWw=\007"
            "apres";
        qint64 at = 0;
        for (const char c : stream) // un octet par message : aucune coupure ne doit aider
            guest->handlePeerMessage(data(QByteArray(1, c), double(at++)));
        QTRY_VERIFY_WITH_TIMEOUT(screen("invite").contains("apres"), 10000);
        const QString s = screen("invite");
        QVERIFY(s.contains("\033[1;31mrouge\033[0m \u00e9t\u00e9 \u201dguillemets\u201d"));
        QVERIFY(s.contains("\033]0;titre permis\007"));
        QVERIFY(s.contains("\033]11;#102030"));
        QVERIFY(s.contains("https://exemple.org/") && s.contains("lien") && s.contains("piege"));
        for (const char *bad : {"Y3VybCBtYWw", "L2V0Yy9wYXNzd2Q", "file:///", "tmux;"})
            QVERIFY2(!s.contains(bad), bad);
        guest->end("fin");
    }

    // Positions absurdes : ni débordement, ni affichage figé
    void absurdOffsetsAreIgnored()
    {
        setKeys("invite", "sleep 10\n");
        auto guest = alone(TerminalSession::Guest, false);
        QString error;
        QVERIFY2(guest->start(&error), qPrintable(error));
        for (const double o : {1e300, 9.3e18, 9.2e18}) {
            guest->handlePeerMessage(data("x", o));
            guest->handlePeerMessage({{"t", "term-data"}, {"sid", "sid-1"}, {"o", o}, {"gap", true}});
        }
        guest->handlePeerMessage(data("toujours-la", 0));
        QTRY_VERIFY_WITH_TIMEOUT(screen("invite").contains("toujours-la"), 5000);
        guest->end("fin");
    }

    // L'hôte déverse plus vite que la fenêtre de l'invité n'affiche : la mémoire reste bornée, et la suite est
    // redemandée quand la fenêtre suit de nouveau
    void slowWindowDoesNotFillMemory()
    {
        QFile manual(m_dir.filePath("invite.manual"));
        QVERIFY(manual.open(QIODevice::WriteOnly));
        manual.close();
        auto guest = alone(TerminalSession::Guest, false);
        QList<qint64> resumes;
        connect(guest.get(), &TerminalSession::sendToPeer, this, [&](const QJsonObject &o) {
            if (o.value("t") == "term-resume")
                resumes << qint64(o.value("o").toDouble());
        });
        QString error;
        const bool started = guest->start(&error);
        QFile sock(m_dir.filePath("invite.sock"));
        QTRY_VERIFY(sock.exists());
        manual.remove();
        QVERIFY2(started, qPrintable(error));
        QVERIFY(sock.open(QIODevice::ReadOnly));
        QLocalSocket window;
        window.setReadBufferSize(1024); // elle ne lit presque rien
        window.connectToServer(QString::fromUtf8(sock.readAll()));
        sock.remove();
        QTRY_COMPARE(guest->findChildren<QLocalSocket *>().size(), 1);
        QLocalSocket *out = guest->findChildren<QLocalSocket *>().first();
        const QByteArray chunk(32 * 1024, 'x');
        qint64 at = 0;
        for (int i = 0; i < 1000; ++i, at += chunk.size())
            guest->handlePeerMessage(data(chunk, double(at)));
        QVERIFY2(out->bytesToWrite() < 8 * 1024 * 1024, qPrintable(QString::number(out->bytesToWrite())));
        resumes.clear();
        window.setReadBufferSize(0);
        connect(&window, &QLocalSocket::readyRead, &window, [&] { window.readAll(); });
        window.readAll();
        QTRY_COMPARE(resumes.size(), 1);
        QVERIFY(resumes.first() > 0 && resumes.first() < at);
        guest->end("fin");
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
