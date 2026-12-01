#include "lettro.h"

#include <QCryptographicHash>
#include <QSet>
#include <QtTest>

using namespace Lettro;

// Mot du jour : liste figée, même mot pour tous, marques des lettres, vérification des résultats publiés
class TestLettro : public QObject
{
    Q_OBJECT

private:
    static QString marks(const QString &guess, const QString &word)
    {
        QString out;
        for (Mark m : mark(guess, word))
            out += m == Mark::Correct ? 'V' : m == Mark::Present ? 'J' : '.';
        return out;
    }

private slots:
    // La liste ne doit jamais changer (tous les membres doivent tirer le même mot) : son empreinte est figée
    void wordListIsFrozen()
    {
        const QStringList &list = words();
        QCOMPARE(list.size(), 804);
        QCOMPARE(QSet<QString>(list.cbegin(), list.cend()).size(), list.size()); // pas de doublon
        for (const QString &w : list)
            QVERIFY2(normalize(w) == w, qPrintable(w)); // 5 lettres A–Z
        QStringList sorted = list;
        sorted.sort();
        QCOMPARE(sorted, list);
        QCOMPARE(QCryptographicHash::hash(list.join(' ').toLatin1(), QCryptographicHash::Sha256).toHex().left(16),
                 QByteArray("082caffcb4e5362a"));
    }

    void normalization()
    {
        QCOMPARE(normalize("école"), QString("ECOLE"));
        QCOMPARE(normalize("  Forêt "), QString("FORET"));
        QCOMPARE(normalize("Noël!"), QString());
        QCOMPARE(normalize("coeur"), QString("COEUR"));
        QCOMPARE(normalize("cœurs"), QString()); // Œ → OE : 6 lettres
        QCOMPARE(normalize("vœux"), QString("VOEUX"));
        QCOMPARE(normalize("chat"), QString());
        QCOMPARE(normalize("chats1"), QString());
        QCOMPARE(normalize("ça va"), QString());
    }

    void marking()
    {
        QCOMPARE(marks("ARBRE", "ARBRE"), QString("VVVVV"));
        QCOMPARE(marks("ROUTE", "TERRE"), QString("J..JV"));
        // Lettres en double : les bien placées d'abord, puis « ailleurs » tant qu'il en reste dans le mot
        QCOMPARE(marks("ALLER", "BALLE"), QString("JJVJ.")); // BALLE a deux L : l'un placé, l'autre ailleurs
        QCOMPARE(marks("LILAS", "BALLE"), QString("J.VJ."));
        QCOMPARE(marks("LLLLL", "BALLE"), QString("..VV.")); // deux L seulement, tous deux placés
        QCOMPARE(marks("ELEVE", "TERRE"), QString("J...V")); // deux E : le dernier placé, un seul ailleurs
    }

    void wordOfTheDay()
    {
        const QDate day(2026, 12, 1);
        QCOMPARE(wordOf("conversation", day), wordOf("conversation", day));
        QVERIFY(words().contains(wordOf("conversation", day)));
        // Chaque conversation parcourt toute la liste, dans son ordre, sans répétition
        QSet<QString> seen;
        for (int i = 0; i < words().size(); ++i)
            seen.insert(wordOf("conversation", day.addDays(i)));
        QCOMPARE(seen.size(), words().size());
        QCOMPARE(wordOf("conversation", day.addDays(int(words().size()))), wordOf("conversation", day));
        int same = 0;
        for (int i = 0; i < 30; ++i)
            same += wordOf("conversation", day.addDays(i)) == wordOf("autre", day.addDays(i));
        QVERIFY(same < 3);
        QVERIFY(!wordOf("conversation", QDate(2020, 1, 1)).isEmpty()); // avant le jour 0 aussi
        // Figé : le même mot partout et pour toujours
        QCOMPARE(wordOf("conversation", day), QString("ROSEE"));
    }

    void resultChecks()
    {
        const QDate day(2026, 12, 1);
        Rules rules("conversation");
        const QString answer = rules.word(day);
        const QString other = answer == "ARBRE" ? "TERRE" : "ARBRE";
        auto check = [&](const QStringList &guesses, qint64 ms = 42000) {
            return rules.check(day, encodeResult(guesses, ms));
        };
        const auto first = check({answer});
        QVERIFY(first && first->solved);
        QCOMPARE(first->rank, 1);
        QCOMPARE(first->ms, qint64(42000));
        const auto third = check({other, other, answer});
        QVERIFY(third && third->solved);
        QCOMPARE(third->rank, 3);
        const auto lost = check({other, other, other, other, other, other});
        QVERIFY(lost && !lost->solved);
        QVERIFY(!check({other, other}));                          // pas finie
        QVERIFY(!check({answer, other}));                         // jouée après avoir trouvé
        QVERIFY(!check({other, other, other, other, other, other, answer})); // 7 essais
        QVERIFY(!check({"arbre"}));                               // pas normalisé
        QVERIFY(!rules.check(day, "x;ARBRE"));
        QVERIFY(!rules.check(day.addDays(1), encodeResult({answer}, 1000)) || rules.word(day.addDays(1)) == answer);

        QStringList guesses;
        qint64 ms = 0;
        QVERIFY(decodeResult(encodeResult({"ARBRE", "TERRE"}, 1234), &guesses, &ms));
        QCOMPARE(guesses, QStringList({"ARBRE", "TERRE"}));
        QCOMPARE(ms, qint64(1234));
    }
};

QTEST_GUILESS_MAIN(TestLettro)
#include "tst_lettro.moc"
