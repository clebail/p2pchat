#include "fuzztargets.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

// Les analyseurs face à n'importe quelles données (cf. tests/fuzz/fuzztargets.h) : les exemples, puis des variantes
// tirées d'une graine fixe. Rien à vérifier ici que de ne pas planter ni se figer ; la CI les joue aussi sous
// AddressSanitizer et UBSan. La recherche de nouveaux cas se fait avec tests/fuzz.
class TestFuzz : public QObject
{
    Q_OBJECT

private slots:
    void survives_data()
    {
        QTest::addColumn<QString>("target");
        for (const QString &t : Fuzz::targets())
            QTest::newRow(qPrintable(t)) << t;
    }
    void survives()
    {
        QFETCH(QString, target);
        const QList<QByteArray> examples = Fuzz::examples(target);
        QVERIFY(!examples.isEmpty());
        std::mt19937 random(2026);
        QElapsedTimer total;
        total.start();
        const auto play = [&](const QByteArray &data) {
            QElapsedTimer one;
            one.start();
            Fuzz::run(target, data);
            if (one.elapsed() > 10000) // figé : très au-delà de ce que demande une machine lente
                QFAIL(qPrintable(QStringLiteral("%1 ms : %2").arg(one.elapsed()).arg(QString::fromLatin1(data.toHex().left(2000)))));
        };
        for (const QByteArray &e : examples)
            play(e);
        int played = 0;
        QByteArray current;
        while (played < 3000 && total.elapsed() < 10000 && !QTest::currentTestFailed()) {
            if (played % 5 == 0)
                current = examples.at(int(random() % uint(examples.size())));
            current = Fuzz::mutate(target, current, random); // jusqu'à cinq déformations de suite
            play(current);
            ++played;
        }
        qInfo("%d variantes", played);
    }

    void cleanupTestCase() { Fuzz::cleanup(); }
};

QTEST_MAIN(TestFuzz)
#include "tst_fuzz.moc"
