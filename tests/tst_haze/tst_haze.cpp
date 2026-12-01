#include "crypto.h"
#include "gamerecord.h"
#include "haze.h"
#include "hazerules.h"

#include <QElapsedTimer>
#include <QtTest>

using namespace Haze;

// Puzzle du jour : générateur reproductible partout, solution unique, vérification des chemins
class TestHaze : public QObject
{
    Q_OBJECT

private:
    // Grille sans mur, numéros donnés (case -> numéro)
    static Puzzle grid(int size, const QVector<QPair<int, int>> &numbers)
    {
        Puzzle p;
        p.size = size;
        p.numbers = QVector<int>(size * size, 0);
        p.wallRight = QVector<bool>(size * size, false);
        p.wallDown = QVector<bool>(size * size, false);
        for (const auto &[cell, number] : numbers)
            p.numbers[cell] = number;
        return p;
    }

private slots:
    // Mêmes nombres sous Linux, macOS et Windows : valeurs figées
    void randomIsReproducible()
    {
        Random r(42);
        QCOMPARE(r.next(), Q_UINT64_C(0xBDD732262FEB6E95));
        QCOMPARE(r.next(), Q_UINT64_C(0x28EFE333B266F103));
        Random s(7);
        for (int i = 0; i < 1000; ++i) {
            const int v = s.below(6);
            QVERIFY(v >= 0 && v < 6);
        }
    }

    void seedDependsOnConversationAndDay()
    {
        const QDate day(2026, 12, 1);
        QCOMPARE(seedFor("abc", day), seedFor("abc", day));
        QVERIFY(seedFor("abc", day) != seedFor("abd", day));
        QVERIFY(seedFor("abc", day) != seedFor("abc", day.addDays(1)));
    }

    // La grille d'une graine donnée ne doit jamais changer (ni d'une plateforme à l'autre, ni d'une version à
    // l'autre : tous les membres doivent voir la même)
    void generationIsFrozen()
    {
        const Puzzle p = generate(seedFor("conversation", QDate(2026, 12, 1)));
        const QString expected = QStringLiteral(
                                " .  1  .  .  .  .\n"
                                "                  \n"
                                " .  .  .  .  2  .\n"
                                "                  \n"
                                " .  .  .  .  4  .\n"
                                "                  \n"
                                " .  8  7  .  .  .\n"
                                "                  \n"
                                " .  .  9  .  .  .\n"
                                "                  \n"
                                " 6  5  .  .  3  .\n");
        QCOMPARE(p.toString(), expected);

        // Avec des murs, et le chemin tiré
        const Puzzle q = generate(seedFor("conversation", QDate(2026, 12, 2)));
        const QString withWalls = QStringLiteral(
                                 " .  .  .  .  7  1\n"
                                 "                  \n"
                                 " 5  .  .  .| .  .\n"
                                 "                  \n"
                                 " .  .  4  .  6  .\n"
                                 "   __             \n"
                                 " .  .  2  .  .  .\n"
                                 "            __    \n"
                                 " .  .| .  .  .  .\n"
                                 "                  \n"
                                 " .  .  .  .  3  .\n");
        QCOMPARE(q.toString(), withWalls);
        QCOMPARE(q.solution, QVector<int>({5,  11, 17, 23, 22, 21, 20, 26, 27, 28, 29, 35, 34, 33, 32, 31, 30, 24,
                                         25, 19, 18, 12, 13, 14, 8,  7,  6,  0,  1,  2,  3,  9,  15, 16, 10, 4}));
    }

    void generatedPuzzlesAreUniqueAndSolvable()
    {
        QElapsedTimer timer;
        timer.start();
        for (quint64 seed = 1; seed <= 15; ++seed) {
            const Puzzle p = generate(seed);
            QCOMPARE(p.size, DefaultSize);
            QVERIFY2(isSolution(p, p.solution), qPrintable(p.toString()));
            QCOMPARE(countSolutions(p, 2, 10000000), 1);
            QVERIFY(p.lastNumber() >= 2);
            QCOMPARE(p.numbers[p.solution.first()], 1);
            QCOMPARE(p.numbers[p.solution.last()], p.lastNumber());
            // Les murs ne coupent pas la solution
            for (int i = 1; i < p.solution.size(); ++i)
                QVERIFY(p.isOpen(p.solution[i - 1], p.solution[i]));
        }
        qInfo("15 grilles en %lld ms", timer.elapsed());
    }

    void pathChecks()
    {
        // 2×2 : 1 en haut à gauche, 2 en bas à gauche ; seule solution 0 → 1 → 3 → 2
        const Puzzle p = grid(2, {{0, 1}, {2, 2}});
        QVERIFY(isSolution(p, {0, 1, 3, 2}));
        QCOMPARE(countSolutions(p), 1);
        QVERIFY(!isSolution(p, {0, 2, 3, 1}));       // finit ailleurs que sur le dernier numéro
        QVERIFY(!isSolution(p, {0, 1, 3}));          // une case oubliée
        QVERIFY(!isSolution(p, {0, 1, 1, 2}));       // une case deux fois
        QVERIFY(!isSolution(p, {0, 3, 1, 2}));       // en diagonale
        QVERIFY(!isSolution(p, {1, 0, 2, 3}));       // départ hors du 1
        QVERIFY(!isSolution(p, {0, 1, 3, 7}));       // hors de la grille
        QVERIFY(!isSolution(p, {}));

        // Numéros dans l'ordre : 1, 2, 3
        const Puzzle q = grid(2, {{0, 1}, {3, 2}, {2, 3}});
        QVERIFY(isSolution(q, {0, 1, 3, 2}));
        const Puzzle r = grid(2, {{0, 1}, {1, 3}, {3, 2}, {2, 4}});
        QVERIFY(!isSolution(r, {0, 1, 3, 2})); // 3 avant 2

        // Un mur interdit le passage
        Puzzle w = grid(2, {{0, 1}, {2, 2}});
        w.wallRight[0] = true;
        QVERIFY(!isSolution(w, {0, 1, 3, 2}));
        QCOMPARE(countSolutions(w), 0);
    }

    // Toute solution valable est acceptée, pas seulement celle tirée à la génération
    void anyValidSolutionCounts()
    {
        const Puzzle p = grid(3, {{0, 1}, {8, 2}});
        QVERIFY(isSolution(p, {0, 1, 2, 5, 4, 3, 6, 7, 8}));
        QVERIFY(isSolution(p, {0, 3, 6, 7, 4, 1, 2, 5, 8}));
        QCOMPARE(countSolutions(p, 10), 2);
    }

    // ---------------------------------------------------------------- Résultats publiés (Board)

    static qint64 noonUtc(const QDate &day) { return QDate(1970, 1, 1).daysTo(day) * 86400000LL + 12 * 3600000LL; }

    // Résultat signé par un poste (la signature n'est pas vérifiée par Daily::Board : GroupNode l'a déjà fait)
    static QJsonObject result(const QString &author, const QDate &day, const QVector<int> &path, qint64 ms,
                              qint64 ts = 0)
    {
        return Games::create(Ed25519::generateSeed(), author, GameName, Daily::roundOf(day), Daily::ResultKind,
                             encodeResult(path, ms), ts ? ts : noonUtc(day));
    }

    void resultEncoding()
    {
        QVector<int> path;
        qint64 ms = 0;
        QVERIFY(decodeResult(encodeResult({3, 1, 2}, 4567), &path, &ms));
        QCOMPARE(path, QVector<int>({3, 1, 2}));
        QCOMPARE(ms, qint64(4567));
        for (const char *bad : {"", "12", "x;1,2", "12;1,a", "12;1;2"})
            QVERIFY2(!decodeResult(bad, &path, &ms), bad);
        QCOMPARE(Daily::roundOf(QDate(2026, 12, 1)), QString("2026-12-01"));
        QCOMPARE(Daily::todayUtc(noonUtc(QDate(2026, 12, 1))), QDate(2026, 12, 1));
    }

    void boardRanksValidResults()
    {
        const QDate day(2026, 12, 1);
        Daily::Board board(std::make_unique<Rules>("conversation"));
        const QVector<int> solution = rulesOf(board).puzzle(day).solution;
        QVector<int> wrong = solution;
        std::swap(wrong[1], wrong[2]);
        // a1 et a2 : deux postes de la même personne (A) ; b ; c triche (chemin faux) ; d joue la veille
        auto playerOf = [](const QString &onion) { return onion.startsWith('a') ? QString("A") : onion; };
        board.add(result("a1", day, solution, 90000));
        board.add(result("a2", day, solution, 60000)); // son meilleur temps compte
        board.add(result("b", day, solution, 75000));
        board.add(result("c", day, wrong, 1000));
        board.add(result("d", day, solution, 5000, noonUtc(day.addDays(-1)))); // publié un autre jour
        board.add(result("e", day, solution, 0));                              // chrono impossible
        board.add(Games::create(Ed25519::generateSeed(), "f", "autre", Daily::roundOf(day), Daily::ResultKind,
                                encodeResult(solution, 10), noonUtc(day))); // un autre jeu
        const QList<Daily::Result> results = board.results(day, playerOf);
        QCOMPARE(results.size(), 2);
        QCOMPARE(results[0].player, QString("A"));
        QCOMPARE(results[0].author, QString("a2"));
        QCOMPARE(results[0].score.ms, qint64(60000));
        QCOMPARE(results[1].player, QString("b"));
        QVERIFY(board.results(day.addDays(1), playerOf).isEmpty());
    }

    void collectiveStreak()
    {
        const QDate today(2026, 12, 10);
        Daily::Board board(std::make_unique<Rules>("conversation"));
        auto self = [](const QString &onion) { return onion; };
        auto solve = [&](const QString &who, const QDate &day) {
            board.add(result(who, day, rulesOf(board).puzzle(day).solution, 30000));
        };
        // 4 joueurs : il en faut 2 par jour. Du 6 au 9 : 2 réussites ; le 5 : une seule
        for (int d = 5; d <= 9; ++d) {
            solve("a", QDate(2026, 12, d));
            if (d != 5)
                solve("b", QDate(2026, 12, d));
        }
        QCOMPARE(Daily::Board::needed(4), 2);
        QCOMPARE(Daily::Board::needed(3), 2);
        QCOMPARE(Daily::Board::needed(1), 1);
        // Aujourd'hui pas encore gagné : la série court jusqu'à hier
        QCOMPARE(board.streak(today, 4, self), 4);
        solve("c", today);
        QCOMPARE(board.streak(today, 4, self), 4);
        solve("d", today);
        QCOMPARE(board.streak(today, 4, self), 5);
        // Un jour manqué la casse
        QCOMPARE(board.streak(today.addDays(2), 4, self), 0);
        QCOMPARE(board.streak(today, 2, self), 6); // à 2 joueurs, un seul suffit : le 5 compte
    }

    // Socle des jeux du jour : une partie manquée est classée après les réussites et ne compte pas pour la série
    void failuresRankLastAndBreakTheStreak()
    {
        // Règles factices : « ok;<essais>;<ms> » ou « raté;<ms> »
        struct Fake : Daily::Rules
        {
            QString game() const override { return "faux"; }
            bool ready(const QDate &) const override { return true; }
            std::any compute(const QDate &) const override { return {}; }
            void install(const QDate &, const std::any &) override {}
            std::optional<Daily::Score> check(const QDate &, const QString &payload) override
            {
                const QStringList p = payload.split(';');
                Daily::Score s;
                s.solved = p.value(0) == "ok";
                s.rank = s.solved ? p.value(1).toInt() : 0;
                s.ms = p.last().toLongLong();
                return s;
            }
        };
        const QDate day(2026, 12, 3);
        Daily::Board board(std::make_unique<Fake>());
        auto play = [&](const QString &who, const QString &payload) {
            board.add(Games::create(Ed25519::generateSeed(), who, "faux", Daily::roundOf(day), Daily::ResultKind,
                                    payload, noonUtc(day)));
        };
        play("a", "raté;1000");
        play("b", "ok;4;90000");
        play("c", "ok;3;120000"); // moins d'essais : devant, malgré le chrono
        play("d", "ok;3;60000");
        auto self = [](const QString &onion) { return onion; };
        const QList<Daily::Result> results = board.results(day, self);
        QCOMPARE(results.size(), 4);
        QCOMPARE(results[0].author, QString("d"));
        QCOMPARE(results[1].author, QString("c"));
        QCOMPARE(results[2].author, QString("b"));
        QCOMPARE(results[3].author, QString("a"));
        QVERIFY(!results[3].score.solved);
        // 8 joueurs : il en faut 4 ; 3 réussites et un échec ne suffisent pas
        QCOMPARE(board.streak(day, 8, self), 0);
        QCOMPARE(board.streak(day, 6, self), 1);
    }

    void budgetIsReported()
    {
        const Puzzle open = grid(6, {{0, 1}, {35, 2}});
        QCOMPARE(countSolutions(open, 1000000, 50), -1);
    }
};

QTEST_GUILESS_MAIN(TestHaze)
#include "tst_haze.moc"
