#include "go.h"
#include "gomatch.h"
#include "gotournament.h"

#include <QtTest>

using namespace Go;

// Règles du go : notation, prises, suicide, ko (superko), fin de partie, décompte par zones, rejeu à l'identique
class TestGo : public QObject
{
    Q_OBJECT

private:
    static int at(const QString &text, int size = DefaultSize)
    {
        bool ok = false;
        const int p = pointFromText(size, text, &ok);
        Q_ASSERT(ok);
        return p;
    }
    // Identifiants de parties et de tournois, liés au poste qui les crée : "<joueur en minuscules>-device"
    static inline const QString G = roundId("a-device", "00000001"); // partie d'Alice
    static inline const QString H = roundId("c-device", "00000002"); // partie de Carole
    static inline const QString T = roundId("a-device", "00000003"); // tournoi d'Alice

    // Enregistrements d'une partie G entre Alice (« A », noirs : elle défie) et Bob (« B »)
    struct Log
    {
        QList<Record> records;
        int clock = 0;
        Record &add(const QString &id, const QString &kind, const QString &payload, const QString &player,
                    const QString &round = G)
        {
            records << Record{id, round, kind, payload, player.toLower() + "-device", player, ++clock * 1000LL};
            return records.last();
        }
        void move(const QString &id, int n, const QString &prev, const QString &point, const QString &player)
        {
            bool ok = false;
            add(id, Kind::Move, encodeMove(n, prev, 9, pointFromText(9, point, &ok)), player);
        }
        Match match() const { return Go::match(records, G); }
    };
    static Log started()
    {
        Log log;
        log.add("c", Kind::Challenge, encodeChallenge(9, Stone::Black, "B"), "A");
        log.add("ok", Kind::Accept, "", "B");
        return log;
    }

    // Joue une suite de coups ; false au premier refusé
    static bool play(Game &game, const QStringList &moves)
    {
        for (const QString &m : moves)
            if (!game.play(at(m, game.size())))
                return false;
        return true;
    }

private slots:
    void notation()
    {
        QCOMPARE(pointToText(9, 0), QString("A9"));
        QCOMPARE(pointToText(9, 80), QString("J1")); // pas de I
        QCOMPARE(pointToText(9, Pass), QString("pass"));
        QVERIFY(pointToText(9, 81).isEmpty());
        QCOMPARE(pointFromText(9, "a1"), 72);
        QCOMPARE(pointFromText(9, " Pass "), Pass);
        for (const char *bad : {"I5", "K1", "A0", "A10", "A01", "Z", "", "E5x"}) {
            bool ok = true;
            pointFromText(9, bad, &ok);
            QVERIFY2(!ok, bad);
        }
        for (int size : {5, 9, 13, 19})
            for (int p = 0; p < size * size; ++p) {
                bool ok = false;
                QCOMPARE(pointFromText(size, pointToText(size, p), &ok), p);
                QVERIFY(ok);
            }
        QCOMPARE(pointToText(19, 0), QString("A19"));
        QCOMPARE(Game(3).size(), MinSize);
        QCOMPARE(Game(25).size(), MaxSize);
    }

    void captures()
    {
        Game game;
        QCOMPARE(game.toPlay(), Stone::Black);
        QVERIFY(play(game, {"B1", "A1", "A2"})); // A1 n'a plus de liberté
        QCOMPARE(game.at(at("A1")), Stone::Empty);
        QCOMPARE(game.prisoners(Stone::Black), 1);
        QCOMPARE(game.prisoners(Stone::White), 0);
        QCOMPARE(game.toPlay(), Stone::White);
        QCOMPARE(game.lastMove(), at("A2"));

        // Un groupe de deux pierres pris d'un coup
        Game group;
        QVERIFY(play(group, {"D5", "E5", "D4", "E4", "F5", "J9", "F4", "J8", "E6", "J7", "E3"}));
        QCOMPARE(group.at(at("E5")), Stone::Empty);
        QCOMPARE(group.at(at("E4")), Stone::Empty);
        QCOMPARE(group.prisoners(Stone::Black), 2);
        QCOMPARE(group.chainOf(at("D5")).size(), 2);
        QVERIFY(group.chainOf(at("E5")).isEmpty());
    }

    void suicideIsRefused()
    {
        Game game;
        QVERIFY(play(game, {"B1", "J9", "A2"}));
        QCOMPARE(game.check(at("A1")), Game::Error::Suicide);
        QVERIFY(!game.play(at("A1")));
        QCOMPARE(game.at(at("A1")), Stone::Empty);
        QCOMPARE(game.toPlay(), Stone::White); // rien n'a changé
        QCOMPARE(game.moves().size(), 3);
        QCOMPARE(game.check(at("B1")), Game::Error::Occupied);
        QCOMPARE(game.check(81), Game::Error::OutOfBoard);
        QCOMPARE(game.check(-7), Game::Error::OutOfBoard);
    }

    // Ko : reprendre tout de suite recréerait la position d'avant, refusé ; permis après un échange ailleurs
    void koNeedsAMoveElsewhere()
    {
        Game game;
        QVERIFY(play(game, {"C5", "E6", "D6", "E4", "D4", "F5", "H2", "D5", "E5"})); // Noir prend D5
        QCOMPARE(game.at(at("D5")), Stone::Empty);
        QCOMPARE(game.prisoners(Stone::Black), 1);
        QCOMPARE(game.check(at("D5")), Game::Error::Superko);
        QVERIFY(!game.play(at("D5")));
        QVERIFY(play(game, {"A1", "A9"})); // menace et réponse ailleurs
        QVERIFY(game.play(at("D5")));     // Blanc reprend
        QCOMPARE(game.at(at("E5")), Stone::Empty);
        QCOMPARE(game.prisoners(Stone::White), 1);
        QCOMPARE(game.check(at("E5")), Game::Error::Superko); // et Noir à son tour doit attendre
    }

    void twoPassesEndTheGame()
    {
        Game game;
        QVERIFY(game.play(Pass));
        QVERIFY(game.play(at("E5")));
        QVERIFY(game.play(Pass));
        QVERIFY(!game.over()); // les passes doivent se suivre
        QVERIFY(game.play(Pass));
        QVERIFY(game.over());
        QCOMPARE(game.check(at("A1")), Game::Error::Over);
        QVERIFY(!game.play(Pass));
        QCOMPARE(game.moves(), QVector<int>({Pass, at("E5"), Pass, Pass}));
    }

    void areaScoring()
    {
        Game empty;
        QCOMPARE(empty.score().black, 0);
        QCOMPARE(empty.score().white, DefaultKomiHalves);
        QCOMPARE(empty.score().winner(), Stone::White);

        // Un mur noir en colonne E, un mur blanc en colonne F : 45 points contre 36 + 7,5
        Game game;
        for (int row = 1; row <= 9; ++row)
            QVERIFY(play(game, {QString("E%1").arg(row), QString("F%1").arg(row)}));
        Game::Score s = game.score();
        QCOMPARE(s.black, 90);
        QCOMPARE(s.white, 72 + 15);
        QCOMPARE(s.winner(), Stone::Black);
        QCOMPARE(s.marginHalves(), 3);

        // Une pierre blanche dans la zone noire : tant qu'elle n'est pas déclarée morte, la zone est neutre
        QVERIFY(play(game, {"pass", "B5"}));
        s = game.score();
        QCOMPARE(s.black, 18);
        QCOMPARE(s.white, 74 + 15);
        QCOMPARE(game.areas().at(at("A1")), Stone::Empty);
        const QVector<int> dead = game.chainOf(at("B5"));
        QCOMPARE(dead, QVector<int>({at("B5")}));
        s = game.score(QSet<int>(dead.cbegin(), dead.cend()));
        QCOMPARE(s.black, 90);
        QCOMPARE(s.white, 87);
        QCOMPARE(game.areas({at("B5")}).at(at("B5")), Stone::Black);
    }

    void matchPayloads()
    {
        int size = 0;
        Stone color = Stone::Empty;
        QString opponent;
        int days = 0;
        QVERIFY(decodeChallenge(encodeChallenge(13, Stone::White, "bob", 7), &size, &color, &opponent, &days));
        QCOMPARE(size, 13);
        QCOMPARE(color, Stone::White);
        QCOMPARE(opponent, QString("bob"));
        QCOMPARE(days, 7);
        QVERIFY(decodeChallenge(encodeChallenge(9, Stone::Black, "bob"), &size, &color, &opponent, &days));
        QCOMPARE(days, DefaultMoveDays);
        QVERIFY(!decodeChallenge("10;b;3;bob", &size, &color, &opponent)); // 9, 13 ou 19
        QVERIFY(!decodeChallenge("9;x;3;bob", &size, &color, &opponent));
        QVERIFY(!decodeChallenge("9;b;3;", &size, &color, &opponent));
        QVERIFY(!decodeChallenge("9;b;2;bob", &size, &color, &opponent)); // 1, 3 ou 7 jours
        QVERIFY(!decodeChallenge("9;b;bob", &size, &color, &opponent));

        int n = 0, point = 0;
        QString prev;
        QVERIFY(decodeMove(encodeMove(1, "", 9, at("C7")), 9, &n, &prev, &point));
        QCOMPARE(n, 1);
        QVERIFY(prev.isEmpty());
        QCOMPARE(point, at("C7"));
        QVERIFY(decodeMove(encodeMove(2, "abc", 9, Pass), 9, &n, &prev, &point));
        QCOMPARE(point, Pass);
        QCOMPARE(prev, QString("abc"));
        QVERIFY(!decodeMove("1;abc;C7", 9, &n, &prev, &point)); // le premier ne cite rien
        QVERIFY(!decodeMove("2;;C7", 9, &n, &prev, &point));    // les autres, si
        QVERIFY(!decodeMove("2;abc;Z9", 9, &n, &prev, &point));
        QVERIFY(!decodeMove("0;;C7", 9, &n, &prev, &point));
    }

    // Défi, réponse, coups chacun son tour, abandon
    void matchLifecycle()
    {
        Log log;
        log.add("c", Kind::Challenge, encodeChallenge(9, Stone::White, "B"), "A");
        Match m = log.match();
        QCOMPARE(m.status, Match::Status::Proposed);
        QCOMPARE(m.white, QString("A"));
        QCOMPARE(m.black, QString("B"));
        QVERIFY(m.toMove().isEmpty());
        log.add("x", Kind::Accept, "", "C"); // un spectateur ne peut pas accepter à la place de Bob
        QCOMPARE(log.match().status, Match::Status::Proposed);
        log.move("early", 1, "", "E5", "B"); // pas encore acceptée : en attente
        QVERIFY(log.match().moveIds.isEmpty());
        log.add("ok", Kind::Accept, "", "B");
        m = log.match();
        QCOMPARE(m.status, Match::Status::Playing);
        QCOMPARE(m.moveIds, QStringList({"early"})); // acceptée : le coup compte
        QCOMPARE(m.toMove(), QString("A"));
        log.move("w1", 2, "early", "E5", "A");  // occupé : ignoré
        log.move("w2", 2, "early", "D5", "B");  // pas son tour
        log.move("w3", 2, "early", "D5", "C");  // pas un joueur
        log.move("w4", 2, "early", "D5", "A");
        m = log.match();
        QCOMPARE(m.moveIds, QStringList({"early", "w4"}));
        QCOMPARE(m.game.at(at("D5")), Stone::White);
        QCOMPARE(m.toMove(), QString("B"));
        QCOMPARE(m.authorOf.value("A"), QString("a-device"));
        log.add("r", Kind::Resign, "w4", "B");
        m = log.match();
        QCOMPARE(m.status, Match::Status::Finished);
        QCOMPARE(m.loser, Stone::Black);
        QCOMPARE(m.winner(), Stone::White);
        QVERIFY(m.toMove().isEmpty());

        // Retrait ou refus ; une acceptation l'emporte sur un retrait croisé
        Log declined;
        declined.add("c", Kind::Challenge, encodeChallenge(9, Stone::Black, "B"), "A");
        declined.add("no", Kind::Decline, "", "A");
        QCOMPARE(declined.match().status, Match::Status::Declined);
        declined.add("ok", Kind::Accept, "", "B");
        QCOMPARE(declined.match().status, Match::Status::Playing);
        // Se défier soi-même : pas de partie
        Log self;
        self.add("c", Kind::Challenge, encodeChallenge(9, Stone::Black, "A"), "A");
        QVERIFY(self.match().id.isEmpty());
        QVERIFY(matches(self.records).isEmpty());
    }

    // Deux coups au même moment : à égalité, le plus petit identifiant ; dès que l'adversaire répond à l'un, c'est lui
    void forksFollowTheLongestLine()
    {
        Log log = started();
        log.move("m1-z", 1, "", "E5", "A");
        log.move("m1-a", 1, "", "C3", "A");
        QCOMPARE(log.match().moveIds, QStringList({"m1-a"}));
        log.move("m2", 2, "m1-z", "D4", "B"); // Bob a vu E5
        Match m = log.match();
        QCOMPARE(m.moveIds, QStringList({"m1-z", "m2"}));
        QCOMPARE(m.game.at(at("C3")), Stone::Empty);
        // Alice ne peut plus revenir dessus : une suite qui part de son autre coup 1 attend une réponse de Bob
        log.move("m3-alt", 3, "m1-a", "G7", "A");
        QCOMPARE(log.match().moveIds, QStringList({"m1-z", "m2"}));
        // L'ordre d'arrivée ne compte pas
        Log reversed;
        for (int i = int(log.records.size()) - 1; i >= 0; --i)
            reversed.records << log.records[i];
        QCOMPARE(reversed.match().moveIds, QStringList({"m1-z", "m2"}));
    }

    // Deux abandons : celui qui cite le coup le plus ancien de la partie retenue ; les coups suivants sont ignorés
    void earliestResignationWins()
    {
        Log log = started();
        log.move("m1", 1, "", "E5", "A");
        log.move("m2", 2, "m1", "D4", "B");
        log.move("m3", 3, "m2", "C3", "A");
        log.add("ra", Kind::Resign, "m3", "A");
        log.add("rb", Kind::Resign, "m1", "B");
        Match m = log.match();
        QCOMPARE(m.status, Match::Status::Finished);
        QCOMPARE(m.loser, Stone::White);
        QCOMPARE(m.moveIds, QStringList({"m1"}));
        QCOMPARE(m.endId, QString("rb"));
        log.add("rx", Kind::Resign, "inconnu", "A"); // cite un coup écarté : ignoré
        QCOMPARE(log.match().endId, QString("rb"));
        log.add("r0", Kind::Resign, "", "A"); // avant tout coup : le plus tôt
        QCOMPARE(log.match().loser, Stone::Black);
        QVERIFY(log.match().moveIds.isEmpty());
    }

    void twoPassesLeadToCounting()
    {
        Log log = started();
        log.move("m1", 1, "", "pass", "A");
        log.move("m2", 2, "m1", "pass", "B");
        QCOMPARE(log.match().status, Match::Status::Counting);
        log.move("m3", 3, "m2", "E5", "A"); // finie : plus de coups
        QCOMPARE(log.match().moveIds.size(), 2);
        log.add("r", Kind::Resign, "m2", "B"); // on peut encore abandonner au décompte
        QCOMPARE(log.match().status, Match::Status::Finished);

        // Plusieurs parties : la plus récemment active d'abord
        log.add("c2", Kind::Challenge, encodeChallenge(19, Stone::Black, "A"), "C", H);
        const QList<Match> all = matches(log.records);
        QCOMPARE(all.size(), 2);
        QCOMPARE(all[0].id, H);
        QCOMPARE(all[0].game.size(), 19);
        QCOMPARE(all[1].id, G);
    }

    // Deux murs (noir en E, blanc en F), une pierre blanche perdue en B5, deux passes : 22 coups, de m1 à m22
    static Log walls()
    {
        Log log = started();
        QString prev;
        int n = 0;
        auto move = [&](const QString &point) {
            ++n;
            const QString id = QString("m%1").arg(n);
            log.move(id, n, prev, point, n % 2 == 1 ? "A" : "B");
            prev = id;
        };
        for (int row = 1; row <= 9; ++row) {
            move(QString("E%1").arg(row));
            move(QString("F%1").arg(row));
        }
        for (const char *m : {"pass", "B5", "pass", "pass"})
            move(m);
        return log;
    }

    void deadPayloads()
    {
        QString pass;
        QSet<int> dead;
        QVERIFY(decodeDead(encodeDead("p", 9, {at("C3"), at("B5")}), 9, &pass, &dead));
        QCOMPARE(pass, QString("p"));
        QCOMPARE(dead, QSet<int>({at("C3"), at("B5")}));
        QCOMPARE(encodeDead("p", 9, {}), QString("p;"));
        QVERIFY(decodeDead("p;", 9, &pass, &dead));
        QVERIFY(dead.isEmpty());
        QVERIFY(!decodeDead(";C3", 9, &pass, &dead));
        QVERIFY(!decodeDead("p;C3,pass", 9, &pass, &dead));
        QVERIFY(!decodeDead("p;Z3", 9, &pass, &dead));
    }

    // Chacun propose, l'adversaire accepte : finie, comptée avec les pierres mortes de la proposition acceptée
    void countingNeedsBothPlayers()
    {
        Log log = walls();
        Match m = log.match();
        QCOMPARE(m.status, Match::Status::Counting);
        QCOMPARE(m.lastMoveId(), QString("m22"));
        log.add("pa", Kind::Dead, encodeDead("m22", 9, {at("B5")}), "A");
        log.add("bad1", Kind::Dead, encodeDead("m22", 9, {at("A1")}), "B"); // pas une pierre
        log.add("bad2", Kind::Dead, encodeDead("m20", 9, {}), "B");         // pas la position actuelle
        log.add("bad3", Kind::Dead, encodeDead("m22", 9, {}), "C");         // pas un joueur
        log.add("own", Kind::Agree, "pa", "A");                             // sa propre proposition
        m = log.match();
        QCOMPARE(m.status, Match::Status::Counting);
        QCOMPARE(m.proposals.size(), 1);
        QVERIFY(m.latestProposal("A") && !m.latestProposal("B"));
        QCOMPARE(m.latestProposal("A")->dead, QSet<int>({at("B5")}));
        QVERIFY(m.toMove().isEmpty());

        log.add("ok-b", Kind::Agree, "pa", "B");
        m = log.match();
        QCOMPARE(m.status, Match::Status::Finished);
        QCOMPARE(m.end, Match::End::Count);
        QCOMPARE(m.endId, QString("ok-b"));
        QCOMPARE(m.dead, QSet<int>({at("B5")}));
        QCOMPARE(m.score.black, 90);
        QCOMPARE(m.score.white, 87);
        QCOMPARE(m.winner(), Stone::Black);

        // Accords croisés (chacun accepte la proposition de l'autre) : le plus petit identifiant
        Log crossed = walls();
        crossed.add("pa", Kind::Dead, encodeDead("m22", 9, {at("B5")}), "A");
        crossed.add("pb", Kind::Dead, encodeDead("m22", 9, {}), "B");
        crossed.add("z-ok-b", Kind::Agree, "pa", "B");
        crossed.add("a-ok-a", Kind::Agree, "pb", "A");
        m = crossed.match();
        QCOMPARE(m.endId, QString("a-ok-a"));
        QVERIFY(m.dead.isEmpty());
        QCOMPARE(m.score.black, 18); // B5 vivante : la zone de gauche est neutre
        QCOMPARE(m.winner(), Stone::White);
    }

    // Désaccord : on reprend, l'adversaire de celui qui a passé en dernier joue ; les propositions d'avant ne comptent
    // plus. Une passe dont le décompte a été accepté ne se reprend pas.
    void resumingAfterTwoPasses()
    {
        Log log = walls();
        log.add("pa", Kind::Dead, encodeDead("m22", 9, {at("B5")}), "A");
        log.add("again", Kind::Resume, "m22", "B");
        Match m = log.match();
        QCOMPARE(m.status, Match::Status::Playing);
        QCOMPARE(m.toMove(), QString("A")); // B a passé en dernier
        QVERIFY(m.proposals.isEmpty());
        // Noir prend B5 (Blanc passe à chaque fois), puis deux passes
        QString prev = "m22";
        int n = 22;
        for (const char *point : {"A5", "pass", "C5", "pass", "B4", "pass", "B6"}) {
            ++n;
            const QString id = QString("m%1").arg(n);
            log.move(id, n, prev, point, n % 2 == 1 ? "A" : "B");
            prev = id;
        }
        m = log.match();
        QCOMPARE(m.moveIds.size(), 29);
        QCOMPARE(m.game.at(at("B5")), Stone::Empty);
        QCOMPARE(m.game.prisoners(Stone::Black), 1);
        log.move("m30", 30, "m29", "pass", "B");
        log.move("m31", 31, "m30", "pass", "A");
        m = log.match();
        QCOMPARE(m.status, Match::Status::Counting);
        QVERIFY(m.proposals.isEmpty()); // « pa » citait l'ancienne passe

        // Accepté puis repris : l'accord l'emporte, les coups d'après sont ignorés
        Log agreed = walls();
        agreed.add("pa", Kind::Dead, encodeDead("m22", 9, {at("B5")}), "A");
        agreed.add("ok", Kind::Agree, "pa", "B");
        agreed.add("again", Kind::Resume, "m22", "A");
        agreed.move("m23", 23, "m22", "A5", "A");
        m = agreed.match();
        QCOMPARE(m.status, Match::Status::Finished);
        QCOMPARE(m.moveIds.size(), 22);
    }

    // Délai par coup (3 jours) : réclamer trop tôt ne sert à rien ; un coup en retard n'y change rien, un coup à temps si
    void timeoutsAfterTheDelay()
    {
        const qint64 delay = DefaultMoveDays * DayMs;
        const qint64 start = started().records.last().ts; // l'acceptation
        auto claim = [](Log &log, const QString &id, const QString &cite, const QString &player, qint64 ts) {
            log.add(id, Kind::Timeout, cite, player).ts = ts;
        };
        auto move = [](Log &log, const QString &id, int n, const QString &prev, const QString &point,
                       const QString &player, qint64 ts) {
            log.move(id, n, prev, point, player);
            log.records.last().ts = ts;
        };

        Log early = started();
        QCOMPARE(early.match().waitingSince, start);
        QCOMPARE(early.match().deadline(), start + delay);
        claim(early, "t", "", "B", start + delay - 1);
        claim(early, "t-a", "", "A", start + delay + 1); // c'est à A de jouer : il ne peut pas réclamer
        QCOMPARE(early.match().status, Match::Status::Playing);

        Log silent = started();
        claim(silent, "t", "", "B", start + delay + 1);
        Match m = silent.match();
        QCOMPARE(m.status, Match::Status::Finished);
        QCOMPARE(m.end, Match::End::Timeout);
        QCOMPARE(m.endId, QString("t"));
        QCOMPARE(m.loser, Stone::Black);
        QCOMPARE(m.winner(), Stone::White);

        Log late = started(); // A joue en retard, B réclame quand même : B gagne, le coup est ignoré
        move(late, "m1", 1, "", "E5", "A", start + delay + 10);
        claim(late, "t", "", "B", start + delay + 20);
        QCOMPARE(late.match().end, Match::End::Timeout);
        QVERIFY(late.match().moveIds.isEmpty());

        Log inTime = started();
        move(inTime, "m1", 1, "", "E5", "A", start + 1000);
        claim(inTime, "t", "", "B", start + delay + 20); // cite le début : A a joué à temps
        QCOMPARE(inTime.match().status, Match::Status::Playing);
        QCOMPARE(inTime.match().waitingSince, start + 1000);
        QString cite;
        QVERIFY(inTime.match().timeoutClaim("A", start + 1000 + delay + 1, &cite));
        QCOMPARE(cite, QString("m1"));
        QVERIFY(!inTime.match().timeoutClaim("A", start + 1000 + delay - 1, &cite));
        QVERIFY(!inTime.match().timeoutClaim("B", start + 1000 + delay + 1, &cite)); // à lui de jouer
        QVERIFY(!inTime.match().timeoutClaim("C", start + 1000 + delay + 1, &cite));

        Log answered = started(); // A en retard, mais B a rejoué depuis : il a accepté le retard
        move(answered, "m1", 1, "", "E5", "A", start + delay + 10);
        move(answered, "m2", 2, "m1", "D5", "B", start + delay + 20);
        claim(answered, "t", "", "B", start + delay + 30);
        QCOMPARE(answered.match().status, Match::Status::Playing);
        QCOMPARE(answered.match().moveIds.size(), 2);

        Log quick; // délai d'un jour
        quick.add("c", Kind::Challenge, encodeChallenge(9, Stone::Black, "B", 1), "A");
        quick.add("ok", Kind::Accept, "", "B");
        claim(quick, "t", "", "B", quick.records.last().ts + DayMs + 1);
        QCOMPARE(quick.match().moveDays, 1);
        QCOMPARE(quick.match().end, Match::End::Timeout);
    }

    // Au décompte : une proposition restée sans réponse dans le délai vaut accord
    void unansweredCountIsAgreed()
    {
        const qint64 delay = DefaultMoveDays * DayMs;
        Log log = walls();
        const qint64 proposed = log.add("pa", Kind::Dead, encodeDead("m22", 9, {at("B5")}), "A").ts;
        QString cite;
        QVERIFY(!log.match().timeoutClaim("A", proposed + delay - 1, &cite));
        QVERIFY(!log.match().timeoutClaim("B", proposed + delay + 1, &cite)); // pas de proposition à lui
        QVERIFY(log.match().timeoutClaim("A", proposed + delay + 1, &cite));
        QCOMPARE(cite, QString("pa"));
        Log answered = log;
        log.add("t", Kind::Timeout, "pa", "A").ts = proposed + delay + 1;
        Match m = log.match();
        QCOMPARE(m.status, Match::Status::Finished);
        QCOMPARE(m.end, Match::End::Count);
        QCOMPARE(m.endId, QString("t"));
        QCOMPARE(m.dead, QSet<int>({at("B5")}));
        QCOMPARE(m.winner(), Stone::Black);

        answered.add("pb", Kind::Dead, encodeDead("m22", 9, {}), "B"); // B a répondu par une autre proposition
        QVERIFY(!answered.match().timeoutClaim("A", proposed + delay + 1, &cite));
        answered.add("t", Kind::Timeout, "pa", "A").ts = proposed + delay + 1;
        QCOMPARE(answered.match().status, Match::Status::Counting);
    }

    void tournamentPayloads()
    {
        int size = 0, days = 0;
        QString name;
        QVERIFY(decodeTournament(encodeTournament(13, 7, " Tournoi; de Noël "), &size, &days, &name));
        QCOMPARE(size, 13);
        QCOMPARE(days, 7);
        QCOMPARE(name, QString("Tournoi; de Noël"));
        QVERIFY(!decodeTournament("9;3;", &size, &days, &name));
        QVERIFY(!decodeTournament("8;3;x", &size, &days, &name));
        QVERIFY(!decodeTournament("9;2;x", &size, &days, &name));
        QVERIFY(!decodeTournament("9;3;" + QString(MaxNameLength + 1, 'x'), &size, &days, &name));
        QCOMPARE(tournamentMatchId("t", 0, 2), QString("t:0:2"));
    }

    // Inscriptions, lancement (la liste de l'organisateur fait foi), une partie par paire, classement
    void tournamentRoundRobin()
    {
        Log log;
        log.add("t0", Kind::Tournament, encodeTournament(9, 3, "Décembre"), "A", T);
        log.add("j1", Kind::Join, "", "B", T);
        log.add("j2", Kind::Join, "", "C", T);
        log.add("j3", Kind::Join, "", "D", T);
        log.add("l3", Kind::Leave, "", "D", T);
        Tournament t = tournament(log.records, T);
        QCOMPARE(t.status, Tournament::Status::Open);
        QCOMPARE(t.organizer, QString("A"));
        QCOMPARE(t.name, QString("Décembre"));
        QCOMPARE(t.entrants, QStringList({"A", "B", "C"}));
        QVERIFY(matches(log.records).isEmpty());

        log.add("s-bad", Kind::Start, "A,B,C", "B", T); // pas l'organisateur
        log.add("s-few", Kind::Start, "A,B", "A", T);   // trop peu
        log.add("s-dup", Kind::Start, "A,B,B", "A", T); // doublon
        log.add("s-ghost", Kind::Start, "A,B,X", "A", T); // X ne s'est jamais inscrit
        QCOMPARE(tournament(log.records, T).status, Tournament::Status::Open);
        log.add("s", Kind::Start, "A,B,C", "A", T);
        log.add("x", Kind::Cancel, "", "A", T); // lancé : l'annulation ne compte plus
        t = tournament(log.records, T);
        QCOMPARE(t.status, Tournament::Status::Running);
        QCOMPARE(t.players, QStringList({"A", "B", "C"}));
        QCOMPARE(t.matchIds, QStringList({tournamentMatchId(T, 0, 1), tournamentMatchId(T, 0, 2), tournamentMatchId(T, 1, 2)}));
        QCOMPARE(t.standings.size(), 3);

        // Les parties existent sans défi : couleurs fixées par les indices, délai depuis le lancement
        const qint64 started = t.started;
        Match ab = match(log.records, tournamentMatchId(T, 0, 1));
        QCOMPARE(ab.status, Match::Status::Playing);
        QCOMPARE(ab.tournamentId, T);
        QCOMPARE(ab.white, QString("A")); // 0 + 1 impair : le second a les noirs
        QCOMPARE(ab.black, QString("B"));
        QCOMPARE(ab.waitingSince, started);
        QCOMPARE(match(log.records, tournamentMatchId(T, 0, 2)).black, QString("A"));
        QCOMPARE(matches(log.records).size(), 3);
        QVERIFY(match(log.records, tournamentMatchId(T, 5, 6)).id.isEmpty());
        QVERIFY(match(log.records, "U:0:1").id.isEmpty());

        // A bat B et C ; B bat C : A premier
        log.add("r1", Kind::Resign, "", "B", tournamentMatchId(T, 0, 1));
        log.add("r2", Kind::Resign, "", "C", tournamentMatchId(T, 0, 2));
        t = tournament(log.records, T);
        QCOMPARE(t.status, Tournament::Status::Running);
        QCOMPARE(t.standings[0].player, QString("A"));
        QCOMPARE(t.standings[0].points, 2);
        log.add("r3", Kind::Resign, "", "C", tournamentMatchId(T, 1, 2));
        t = tournament(log.records, T);
        QCOMPARE(t.status, Tournament::Status::Finished);
        QCOMPARE(t.winners, QStringList({"A"}));
        QCOMPARE(t.standings[1].player, QString("B"));
        QCOMPARE(t.standings[2].points, 0);
        QCOMPARE(t.standings[2].losses, 2);
        QVERIFY(t.finished > 0);

        // Un faux défi qui imite une partie de tournoi : ignoré
        log.add("fake", Kind::Challenge, encodeChallenge(9, Stone::Black, "B"), "A", "Z:0:1");
        QCOMPARE(matches(log.records).size(), 3);
    }

    // Un autre poste ne peut pas s'approprier une partie ni un tournoi en publiant un défi (ou un tournoi) au plus
    // petit identifiant : l'identifiant est lié au poste qui l'a tiré
    void roundsBelongToTheirCreator()
    {
        QCOMPARE(G.size(), RoundIdLength);
        QVERIFY(createdBy(G, "a-device"));
        QVERIFY(!createdBy(G, "c-device"));
        QVERIFY(!createdBy(G, "a-phone")); // même joueur, autre poste : il n'a pas tiré cet identifiant
        QVERIFY(!createdBy(G.left(8) + QString(16, '0'), "a-device"));
        QVERIFY(!createdBy("g", "a-device"));
        QVERIFY(!createdBy(G, ""));
        const QString drawn = newRoundId("a-device");
        QVERIFY(createdBy(drawn, "a-device"));
        QVERIFY(drawn != newRoundId("a-device"));
        QVERIFY(tournamentMatchId(drawn, 8, 9).size() <= 32); // tient dans "rd"

        Log log = started();
        log.add("0", Kind::Challenge, encodeChallenge(9, Stone::Black, "B"), "C"); // plus petit identifiant
        Match m = log.match();
        QCOMPARE(m.challengeId, QString("c"));
        QCOMPARE(m.challenger, QString("A"));
        QCOMPARE(m.black, QString("A"));
        QCOMPARE(m.status, Match::Status::Playing);

        Log foreign; // un défi publié sous l'identifiant d'un autre : pas de partie
        foreign.add("c", Kind::Challenge, encodeChallenge(9, Stone::Black, "A"), "C");
        QVERIFY(foreign.match().id.isEmpty());
        QVERIFY(matches(foreign.records).isEmpty());

        Log t;
        t.add("t0", Kind::Tournament, encodeTournament(9, 3, "Décembre"), "A", T);
        t.add("0", Kind::Tournament, encodeTournament(19, 1, "Volé"), "C", T);
        t.add("x", Kind::Cancel, "", "C", T);
        const Tournament stolen = tournament(t.records, T);
        QCOMPARE(stolen.organizer, QString("A"));
        QCOMPARE(stolen.name, QString("Décembre"));
        QCOMPARE(stolen.status, Tournament::Status::Open);
        Log orphan;
        orphan.add("t0", Kind::Tournament, encodeTournament(9, 3, "Volé"), "C", T);
        QVERIFY(tournaments(orphan.records).isEmpty());
    }

    // Des milliers de réclamations au temps (un adversaire malveillant) : la partie n'est rejouée qu'une fois, pas
    // une fois par réclamation
    void claimFloodStaysCheap()
    {
        Log log = started();
        Game game;
        QString previous;
        int n = 0;
        for (int k = 0; n < 120 && k < 5000; ++k) {
            const int p = (k * 37) % 81;
            if (game.check(p) != Game::Error::None)
                continue;
            game.play(p);
            ++n;
            const QString id = QString("m%1").arg(n);
            log.add(id, Kind::Move, encodeMove(n, previous, 9, p), n % 2 ? "A" : "B");
            previous = id;
        }
        QCOMPARE(n, 120);
        QCOMPARE(log.match().moveIds.size(), 120);
        for (int i = 0; i < 20000; ++i)
            log.add(QString("t%1").arg(i), Kind::Timeout, QString("m%1").arg(1 + i % 120), i % 2 ? "A" : "B");
        QElapsedTimer timer;
        timer.start();
        const Match m = log.match();
        QCOMPARE(m.status, Match::Status::Playing); // toutes à temps : rien ne change
        QCOMPARE(m.moveIds.size(), 120);
        QVERIFY2(timer.elapsed() < 3000, qPrintable(QString("%1 ms").arg(timer.elapsed())));
    }

    void cancelledTournament()
    {
        Log log;
        log.add("t0", Kind::Tournament, encodeTournament(9, 1, "Vite"), "A", T);
        log.add("j", Kind::Join, "", "B", T);
        log.add("x-b", Kind::Cancel, "", "B", T); // pas l'organisateur
        QCOMPARE(tournament(log.records, T).status, Tournament::Status::Open);
        log.add("x", Kind::Cancel, "", "A", T);
        QCOMPARE(tournament(log.records, T).status, Tournament::Status::Cancelled);
        QCOMPARE(tournaments(log.records).size(), 1);
    }

    // Chaque poste rejoue les coups et doit arriver au même plateau ; aucune pierre ne se perd
    void replayIsDeterministic()
    {
        quint64 seed = 12345;
        auto next = [&seed] { // LCG : suite figée, indépendante de la bibliothèque standard
            seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
            return int((seed >> 33) % 82) - 1; // -1 = passe
        };
        int captures = 0, superkos = 0;
        for (int round = 0; round < 20; ++round) {
            Game game;
            int tries = 0;
            while (!game.over() && game.moves().size() < 200 && ++tries < 5000) {
                const int p = next();
                if (p == Pass && game.moves().size() < 150)
                    continue; // pas de fin trop tôt
                superkos += game.check(p) == Game::Error::Superko;
                game.play(p);
            }
            Game replay;
            for (int p : game.moves())
                QVERIFY(replay.play(p));
            int stones = 0;
            for (int p = 0; p < 81; ++p) {
                QCOMPARE(replay.at(p), game.at(p));
                stones += game.at(p) != Stone::Empty;
            }
            const int placed = int(game.moves().size()) - int(game.moves().count(Pass));
            QCOMPARE(stones + game.prisoners(Stone::Black) + game.prisoners(Stone::White), placed);
            QCOMPARE(replay.score().black, game.score().black);
            QCOMPARE(replay.score().white, game.score().white);
            captures += game.prisoners(Stone::Black) + game.prisoners(Stone::White);
        }
        QVERIFY(captures > 100); // des prises, et des ko refusés : le test couvre bien les règles
        QVERIFY(superkos > 0);
    }
};

QTEST_GUILESS_MAIN(TestGo)
#include "tst_go.moc"
