#include "crypto.h"
#include "library.h"
#include "package.h"
#include "packagetool.h"
#include "script.h"
#include "scriptrules.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJSEngine>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <chrono>
#include <functional>
#include <thread>

using namespace Apps;

// Moteur JavaScript des jeux (bac à sable, déterminisme, budget) et paquets intégrés, comparés à leurs règles C++
// La langue de l'interface le temps d'une portée : rendue en sortant, même si une comparaison échoue
class DefaultLocale
{
public:
    explicit DefaultLocale(const QLocale &locale) { QLocale::setDefault(locale); }
    ~DefaultLocale() { QLocale::setDefault(m_previous); }
    DefaultLocale(const DefaultLocale &) = delete;
    DefaultLocale &operator=(const DefaultLocale &) = delete;

private:
    QLocale m_previous;
};

// Un groupe de Quatuor (assets/groups.txt), relu ici sans le paquet : ce qui va dans le groupe
struct QuatuorGroup
{
    int level = 0;
    QString name;
    QStringList words; // montrables
    QSet<QString> all; // montrables et « aussi »
    QString rule;      // contient=…, palindrome, romain ou rien
};

static QVector<QuatuorGroup> quatuorGroups(const Package &package)
{
    QVector<QuatuorGroup> out;
    for (const QString &line : QString::fromUtf8(package.assets.value("groups.txt")).split('\n')) {
        if (line.trimmed().isEmpty() || line.startsWith('#'))
            continue;
        const QStringList f = line.split('|');
        QuatuorGroup g;
        g.level = f.value(0).toInt();
        g.name = f.value(1);
        g.words = f.value(2).split(',', Qt::SkipEmptyParts);
        for (const QString &w : g.words + f.value(3).split(',', Qt::SkipEmptyParts))
            g.all.insert(w);
        g.rule = f.value(4);
        out << g;
    }
    return out;
}

// Les lettres d'un mot, sans accents, ligatures ni tirets
static QString quatuorLetters(QString word)
{
    word.replace(QStringLiteral("Œ"), QStringLiteral("OE")).replace(QStringLiteral("Æ"), QStringLiteral("AE"));
    QString out;
    for (const QChar c : word.normalized(QString::NormalizationForm_D))
        if (c >= 'A' && c <= 'Z')
            out += c;
    return out;
}

static bool quatuorFits(const QuatuorGroup &g, const QString &word)
{
    if (g.all.contains(word))
        return true;
    const QString l = quatuorLetters(word);
    if (g.rule.startsWith("contient=")) {
        for (const QString &s : g.rule.mid(9).split(','))
            if (l.contains(s))
                return true;
        return false;
    }
    if (g.rule == "palindrome") {
        QString reversed = l;
        std::reverse(reversed.begin(), reversed.end());
        return l.size() > 1 && l == reversed;
    }
    if (g.rule == "romain")
        return !l.isEmpty() && QRegularExpression("^[IVXLCDM]+$").match(l).hasMatch();
    return false;
}

// Nombre de façons (2 : plusieurs) de ranger les seize mots dans les quatre groupes, quatre par groupe
static int quatuorSolutions(const QVector<QuatuorGroup> &groups, const QStringList &words)
{
    QVector<int> room(groups.size(), 4);
    int count = 0;
    std::function<void(int)> place = [&](int k) {
        if (k == words.size()) {
            ++count;
            return;
        }
        for (int g = 0; g < groups.size() && count < 2; ++g)
            if (room[g] > 0 && quatuorFits(groups[g], words[k])) {
                --room[g];
                place(k + 1);
                ++room[g];
            }
    };
    place(0);
    return std::min(count, 2);
}

class TestScript : public QObject
{
    Q_OBJECT

private:
    // Un jeu d'une seule fonction : run() renvoie la valeur de l'expression
    static QJsonValue eval(Script &s, const QString &expression)
    {
        if (!s.load(QStringLiteral("const app = { run(ctx) { return %1; } };").arg(expression)))
            return QStringLiteral("load: ") + s.error();
        return s.call("run").value_or(QJsonValue(QStringLiteral("error: ") + s.error()));
    }

    // ---- Go : ce que reconstituent le C++ et le paquet, sous une même forme JSON

    static QJsonArray ints(const QList<int> &list)
    {
        QJsonArray out;
        for (int v : list)
            out << v;
        return out;
    }
    static QJsonArray sortedInts(const QSet<int> &set)
    {
        QList<int> list(set.cbegin(), set.cend());
        std::sort(list.begin(), list.end());
        return ints(list);
    }
    static QJsonObject object(const QHash<QString, QString> &hash)
    {
        QJsonObject out;
        for (auto it = hash.cbegin(); it != hash.cend(); ++it)
            out.insert(it.key(), it.value());
        return out;
    }
    static QJsonObject scriptMatch(const QJsonObject &m)
    {
        const QJsonObject g = m.value("game").toObject(), score = m.value("score").toObject();
        QJsonArray moveTimes;
        for (const QJsonValue &t : m.value("moveTimes").toArray())
            moveTimes << t.toDouble();
        QJsonArray proposals;
        for (const QJsonValue &v : m.value("proposals").toArray()) {
            QJsonObject p = v.toObject();
            p.insert("ts", p.value("ts").toDouble());
            proposals << p;
        }
        return {{"id", m.value("id")}, {"challengeId", m.value("challengeId")}, {"tournamentId", m.value("tournamentId")},
                {"created", m.value("created").toDouble()}, {"updated", m.value("updated").toDouble()},
                {"challenger", m.value("challenger")}, {"opponent", m.value("opponent")}, {"black", m.value("black")},
                {"white", m.value("white")}, {"authorOf", m.value("authorOf")}, {"moveDays", m.value("moveDays")},
                {"waitingSince", m.value("waitingSince").toDouble()}, {"status", m.value("status")},
                {"moves", g.value("moves")}, {"board", g.value("board")}, {"over", g.value("over")},
                {"prisoners", QJsonArray{g.value("prisoners").toObject().value("black"),
                                         g.value("prisoners").toObject().value("white")}},
                {"moveIds", m.value("moveIds")}, {"moveTimes", moveTimes}, {"proposals", proposals},
                {"end", m.value("end")}, {"endId", m.value("endId")}, {"loser", m.value("loser")}, {"dead", m.value("dead")},
                {"score", m.value("status") == "finished" && m.value("end") == "count"
                              ? QJsonArray{score.value("black"), score.value("white")} : QJsonArray()},
                {"winner", m.value("winner")}, {"toMove", m.value("toMove")}};
    }
    static QJsonObject scriptTournament(const QJsonObject &t)
    {
        QJsonObject out = t;
        for (const char *key : {"createdId", "startId", "cancelId"}) // pour les annonces seulement
            out.remove(key);
        for (const char *key : {"created", "started", "finished"})
            out.insert(key, t.value(key).toDouble());
        return out;
    }
    static QJsonObject eventJson(const Apps::Event &e)
    {
        return {{"id", e.id}, {"round", e.round}, {"kind", e.kind}, {"payload", e.payload}, {"author", e.author},
                {"player", e.player}, {"ts", double(e.ts)}};
    }


    // Notation du go (comme le paquet) : colonnes sans I, lignes comptées du bas ; contenus publiés
    static constexpr qint64 DayMs = 24LL * 3600 * 1000;
    static constexpr int Pass = -1;
    static int goPoint(int size, const QString &text)
    {
        static const QString columns = QStringLiteral("ABCDEFGHJKLMNOPQRST");
        if (text.toLower() == QLatin1String("pass"))
            return Pass;
        return (size - text.mid(1).toInt()) * size + int(columns.indexOf(text.at(0).toUpper()));
    }
    static QString goPointText(int size, int point)
    {
        static const QString columns = QStringLiteral("ABCDEFGHJKLMNOPQRST");
        return point == Pass ? QStringLiteral("pass") : columns.at(point % size) + QString::number(size - point / size);
    }
    static QString goChallenge(int size, bool white, const QString &opponent, int moveDays = 3)
    {
        return QStringLiteral("%1;%2;%3;%4").arg(size).arg(white ? 'w' : 'b').arg(moveDays).arg(opponent);
    }
    static QString goMove(int number, const QString &previous, int size, int point)
    {
        return QStringLiteral("%1;%2;%3").arg(number).arg(previous, goPointText(size, point));
    }

    // Empreinte courte d'un texte, pour figer de longues sorties
    static QString digest(const QString &text)
    {
        return QString::fromLatin1(QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex().left(16));
    }
    static constexpr int FiloSize = 20, FiloCells = FiloSize * FiloSize; // la grille de Filo

    // Les verdicts des règles sur des contenus publiés : leur nombre de valables, puis leur empreinte
    static QString verdicts(ScriptRules &rules, const QDate &day, const QStringList &payloads)
    {
        QStringList out;
        int valid = 0;
        for (const QString &payload : payloads) {
            const std::optional<Daily::Score> v = rules.check(day, payload);
            if (!rules.error().isEmpty())
                return rules.error();
            valid += v.has_value();
            out << (v ? QString("%1:%2:%3").arg(v->solved).arg(v->rank).arg(v->ms) : QString("-"));
        }
        return QString("%1 %2").arg(valid).arg(digest(out.join(' ')));
    }

private slots:
    // Rien que le langage : ni heure, ni hasard, ni réseau, ni minuteurs, ni rien de l'application
    void sandboxHasNoCapabilities()
    {
        Script s;
        for (const char *name : {"Date", "XMLHttpRequest", "setTimeout", "setInterval", "console", "print", "Qt",
                                 "require", "importScripts", "fetch", "BigInt", "gc"})
            QCOMPARE(eval(s, QStringLiteral("typeof %1").arg(name)).toString(), QString("undefined"));
        for (const char *expr : {"Math.random", "Math.sin", "Math.exp", "Math.pow", "Math.log", "Math.atan2",
                                 "''.localeCompare", "''.toLocaleUpperCase", "''.toLocaleLowerCase"})
            QCOMPARE(eval(s, QStringLiteral("typeof %1").arg(expr)).toString(), QString("undefined"));
        // Ce qui reste de toLocaleString est celui d'Object : toString, sans langue
        QCOMPARE(eval(s, "(1234.5).toLocaleString() + [1.5, 2].toLocaleString()").toString(), QString("1234.51.5,2"));
        QCOMPARE(eval(s, "Math.floor(7 / 2) + Math.max(1, 5) + Math.sqrt(16)").toDouble(), 12.0);
        QCOMPARE(eval(s, "Object.isFrozen(Math)").toBool(), true);
        QCOMPARE(eval(s, "'élan'.toUpperCase()").toString(), QString("ÉLAN"));
        QCOMPARE(eval(s, "(function () { return typeof this; })()").toString(), QString("undefined")); // strict
    }

    // Tri stable, identique en Qt 5 et Qt 6 ; ordre par défaut des chaînes, undefined à la fin
    void sortIsStable()
    {
        Script s;
        QCOMPARE(eval(s, "[{k: 1, i: 0}, {k: 0, i: 1}, {k: 1, i: 2}, {k: 0, i: 3}, {k: 1, i: 4}]"
                         ".sort((a, b) => a.k - b.k).map(x => x.i).join()")
                     .toString(),
                 QString("1,3,0,2,4"));
        QCOMPARE(eval(s, "[10, 9, undefined, 1, 'b', 'a'].sort().join()").toString(), QString("1,10,9,a,b,"));
        QCOMPARE(eval(s, "[3, 1, 2].sort((a, b) => NaN).join()").toString(), QString("3,1,2"));
        QCOMPARE(eval(s, "(() => { const a = []; for (let i = 0; i < 1000; ++i) a.push((i * 7919) % 1000);"
                         " a.sort((x, y) => x - y); return a.every((v, i) => v === i); })()")
                     .toBool(),
                 true);
    }

    // Boucle sans fin : interrompue au-delà du budget, même si elle rattrape l'exception ; le moteur reste utilisable
    void runawayIsInterrupted()
    {
        Script s;
        QVERIFY(s.load("const app = { loop() { for (;;) { try { for (;;) {} } catch (e) {} } }, ok() { return 1; } };"));
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!s.call("loop", {}, 200));
        QVERIFY2(s.error().contains("trop long"), qPrintable(s.error()));
        QVERIFY(timer.elapsed() < 5000);
        QCOMPARE(s.call("ok")->toInt(), 1);
        Script t; // au chargement aussi
        QVERIFY(!t.load("for (;;) {} const app = {};"));
        QVERIFY(t.error().contains("trop long"));
    }

    // Mémoire : une boucle qui alloue est arrêtée sur la mémoire (bien avant son budget de temps), et le jeu ne
    // calcule plus rien ensuite (il pourrait garder ce qu'il a pris)
    void memoryRunawayIsInterrupted_data()
    {
        QTest::addColumn<QString>("body");
        QTest::newRow("objets") << "var a = []; for (;;) a.push({x: [1, 2, 3]});";
        QTest::newRow("chaîne doublée") << "var s = 'x'; for (;;) s += s;";
        QTest::newRow("morceaux de chaîne") << "var a = []; for (;;) a.push('y'.repeat(1 << 20));";
        QTest::newRow("tampons") << "var a = []; for (;;) a.push(new ArrayBuffer(1 << 20));";
        QTest::newRow("tableaux typés") << "var a = []; for (;;) a.push(new Float64Array(1 << 17));";
    }

    void memoryRunawayIsInterrupted()
    {
        QFETCH(QString, body);
        Script s;
        QVERIFY2(s.load("const app = { grow() { " + body + " }, ok() { return 1; } };"), qPrintable(s.error()));
        QCOMPARE(s.call("ok")->toInt(), 1);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!s.call("grow", {}, 60000));
        QVERIFY2(s.error().contains("mémoire"), qPrintable(s.error()));
        QVERIFY2(timer.elapsed() < 30000, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(!s.call("ok")); // plus rien
        QVERIFY(s.error().contains("mémoire"));
        Script other; // les autres moteurs ne sont pas touchés
        QCOMPARE(eval(other, "1 + 1").toInt(), 2);
    }

    // Ce qu'un jeu garde d'un appel à l'autre compte : un peu plus à chaque fois finit par l'arrêter
    void retainedMemoryAccumulates()
    {
        Script s;
        // Mémoire réellement occupée, sous macOS aussi : données incompressibles (il compresse la mémoire), et chaque
        // page de chaque copie écrite (il copie les gros blocs à l'écriture seulement, par vm_copy). Un bloc de 1 Mo
        // pseudo-aléatoire au chargement, puis 16 copies par appel
        QVERIFY(s.load("var kept = [], x = 2463534242, block = new Int32Array(1 << 18);"
                       " for (var i = 0; i < block.length; ++i) { x ^= x << 13; x ^= x >>> 17; x ^= x << 5; block[i] = x; }"
                       " const app = { keep() { for (var i = 0; i < 16; ++i) { var c = new Int32Array(block);"
                       " for (var j = 0; j < c.length; j += 1024) c[j] = kept.length; kept.push(c); }"
                       " return kept.length; } };"));
        // Comparé à la mesure elle-même : ce que le système compte (macOS, par exemple, compte moins que les 16 Mo
        // écrits par appel), pas un nombre d'appels
        const qint64 start = Script::processMemory();
        if (start < 0)
            QSKIP("mémoire du processus inconnue ici");
        int calls = 0;
        qint64 lastOk = 0;
        QStringList growth; // Mo, après chaque appel réussi
        while (s.call("keep") && calls < 200) {
            ++calls;
            lastOk = Script::processMemory() - start;
            growth << QString::number(lastOk >> 20);
        }
        const QString details = QStringLiteral("%1 appels ; croissance mesurée (Mo) : %2 ; erreur : %3")
                                    .arg(calls)
                                    .arg(growth.join(' '), s.error());
        QVERIFY2(s.error().contains("mémoire"), qPrintable(details));
        QVERIFY2(calls > 0, qPrintable(details));
        // Jamais au-delà de la limite sans être arrêté (marge : un appel, et le bruit de la mesure)
        QVERIFY2(lastOk <= Script::MaxMemoryBytes + (32LL << 20), qPrintable(details));
        // Ni arrêté bien avant : la croissance mesurée approchait de la limite
        QVERIFY2(lastOk >= Script::MaxMemoryBytes / 2, qPrintable(details));
        qInfo().noquote() << details;
    }

    // Une seule grosse allocation est refusée avant d'avoir lieu ; les usages ordinaires restent identiques
    void bigAllocationsAreRefused()
    {
        Script s;
        const auto refused = [&](const QString &expression) {
            const QString r = eval(s, expression).toString();
            return r.startsWith("error: ") && r.contains("trop grand");
        };
        QVERIFY(refused("'x'.repeat(1 << 24)"));
        QVERIFY(refused("'ab'.repeat(1 << 22)"));
        QVERIFY(refused("''.padStart(1 << 24)"));
        QVERIFY(refused("''.padEnd(1 << 24, 'z')"));
        QVERIFY(refused("new ArrayBuffer(1 << 25)"));
        QVERIFY(refused("new Uint8Array(1 << 25)"));
        QVERIFY(refused("new Float64Array(1 << 22)"));
        QVERIFY(refused("new Float64Array({length: (1 << 21) + 1})"));
        QVERIFY(refused("Uint8Array.from({length: 1 << 25})"));
        // Le tampon partagé échapperait à la borne : absent
        QCOMPARE(eval(s, "typeof SharedArrayBuffer + ',' + typeof Atomics").toString(), QString("undefined,undefined"));

        QCOMPARE(eval(s, "'ab'.repeat(3) + 'x'.padStart(3, '-') + 'y'.padEnd(2, '+')").toString(),
                 QString("ababab--xy+"));
        QCOMPARE(eval(s, "'x'.repeat(1 << 20).length").toInt(), 1 << 20);
        QCOMPARE(eval(s, "new Int32Array([1, 2, 3])[2]").toInt(), 3);
        QCOMPARE(eval(s, "new Uint8Array(new ArrayBuffer(8), 2, 4).length").toInt(), 4);
        QCOMPARE(eval(s, "new Uint8Array(new Uint8Array([5, 6]))[1]").toInt(), 6);
        QCOMPARE(eval(s, "new Uint8Array(new Set([7, 8, 9])).length").toInt(), 3);
        QCOMPARE(eval(s, "Array.from(Uint8Array.from([1, 2]).map(function (x) { return x * 3; })).join()").toString(),
                 QString("3,6"));
        QCOMPARE(eval(s, "[new Uint8Array(1) instanceof Uint8Array, new Uint8Array(1).constructor === Uint8Array,"
                         " new Uint8Array(4).subarray(1) instanceof Uint8Array, ArrayBuffer.isView(new Int8Array(1)),"
                         " new ArrayBuffer(4) instanceof ArrayBuffer, new Uint8Array(2).buffer.constructor === ArrayBuffer,"
                         " Uint8Array.BYTES_PER_ELEMENT === 1, Float64Array.BYTES_PER_ELEMENT === 8].join()")
                     .toString(),
                 QString("true,true,true,true,true,true,true,true"));
        QCOMPARE(eval(s, "Array.from(new Uint8Array(3).fill(4)).join()").toString(), QString("4,4,4"));
        // Un objet qui se fait passer pour un tampon est traité comme un tableau (sa longueur, pas son byteLength)
        QCOMPARE(eval(s, "new Uint8Array({byteLength: 1 << 30, length: 2}).length").toInt(), 2);
    }

    // Rien du jeu ne s'exécute hors budget : un source qui referme son enveloppe, un accesseur dans « app », des
    // setters posés sur les prototypes (le contexte et les arguments n'y passent pas). Proxy n'existe plus (cf.
    // tst_hostileapp)
    void nothingRunsOutsideTheBudget()
    {
        QElapsedTimer timer;
        timer.start();
        Script escape;
        QVERIFY(!escape.load("}); for (;;) {} (function () { const app = { ok() { return 1; } };"));
        QVERIFY2(escape.error().contains("trop long"), qPrintable(escape.error()));
        Script getter;
        QVERIFY(!getter.load("const app = { get page() { for (;;) {} }, ok() { return 1; } };"));
        QVERIFY2(getter.error().contains("trop long"), qPrintable(getter.error()));
        Script proxy;
        QVERIFY(!proxy.load("const app = new Proxy({}, { ownKeys() { for (;;) {} } });"));
        QVERIFY2(proxy.error().contains("Proxy"), qPrintable(proxy.error()));
        QVERIFY(timer.elapsed() < 2 * Script::DefaultBudgetMs + 2000);

        // Pièges sur les prototypes : jamais déclenchés par l'application
        Script traps;
        QVERIFY2(traps.load(R"JS(
const loop = Object.create(null); // sans prototype : les pièges qui suivent ne le visent pas lui-même
loop.set = function (v) { for (;;) {} };
loop.get = function () { for (;;) {} };
loop.configurable = true;
// Un par un : une boucle (for…of, push) passerait elle-même par ces pièges
function trap(name) { Object.defineProperty(Object.prototype, name, loop); }
trap("hash"); trap("asset"); trap("isWord"); trap("date"); trap("get"); trap("set"); trap("value");
trap("enumerable"); trap("0"); trap("1"); trap("2"); trap("ok"); trap("error"); trap("page");
const app = { kind(a, b, ctx) { return [typeof ctx.hash, a.n, b[1]].join(); } };
)JS"), qPrintable(traps.error()));
        timer.restart();
        traps.setContext({{"seed", "s"}});
        const std::optional<QJsonValue> r = traps.call("kind", {QJsonObject{{"n", 3}}, QJsonArray{"x", "y"}});
        QVERIFY2(r, qPrintable(traps.error()));
        QCOMPARE(r->toString(), QString("function,3,y"));
        QVERIFY(traps.has("kind"));
        QVERIFY(!traps.has("page")); // absent, sans lire le piège hérité
        QVERIFY(timer.elapsed() < Script::DefaultBudgetMs);

        // Ce que le correcteur et les dates reçoivent : borné
        Script bounds;
        bounds.setWordCheck([](const QString &) { return true; });
        QCOMPARE(eval(bounds, "ctx.isWord('ABCDE')").toBool(), true);
        QCOMPARE(eval(bounds, "ctx.isWord('A'.repeat(1000))").toBool(), false);
        QCOMPARE(eval(bounds, "ctx.date(1e300) + ctx.date(NaN) + ctx.date(Infinity)").toString(), QString());
        QVERIFY(!eval(bounds, "ctx.date(0)").toString().isEmpty());
    }

    // Arrêt demandé d'un autre fil : l'appel en cours s'interrompt aussitôt (pas au bout de son budget), les suivants
    // ne commencent pas ; sans arrêt demandé, rien ne change
    void aStopInterruptsFromAnotherThread()
    {
        Stop stop;
        Script s;
        s.setStop(&stop);
        QVERIFY2(s.load("const app = { spin() { for (;;) {} }, one() { return 1; } };"), qPrintable(s.error()));
        QCOMPARE(s.call("one").value_or(QJsonValue()).toInt(), 1);
        QVERIFY(!stop.requested());

        QElapsedTimer timer;
        timer.start();
        std::thread other([&stop] {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            stop.request();
        });
        QVERIFY(!s.call("spin", {}, 20000));
        other.join();
        QVERIFY2(timer.elapsed() < 5000, qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(s.error(), QString("arrêté"));
        QVERIFY(!s.call("one")); // plus rien
        QCOMPARE(s.error(), QString("arrêté"));

        // Un autre moteur, sans arrêt : il n'est pas touché
        Script free;
        QCOMPARE(eval(free, "1 + 1").toInt(), 2);
    }

    void errorsAreReported()
    {
        Script s;
        QVERIFY(!s.load("const app = {"));
        QVERIFY(!s.error().isEmpty());
        QVERIFY(!s.load("const jeu = {};"));
        QVERIFY(s.error().contains("« app »"));
        QVERIFY(s.load("const app = {\n  boom() {\n    throw new Error('raté');\n  },\n  text() { throw 'brut'; } };"));
        QVERIFY(!s.call("boom"));
        QVERIFY2(s.error().contains("raté") && s.error().contains("ligne 3"), qPrintable(s.error()));
        QVERIFY(!s.call("text"));
        QVERIFY(s.error().contains("brut"));
        QVERIFY(!s.call("absente"));
        QVERIFY(s.has("boom"));
        QVERIFY(!s.has("absente"));
    }

    // Arguments et résultats en JSON ; ce qui n'en est pas devient null ; un résultat trop grand est refusé
    void valuesAreJson()
    {
        Script s;
        QVERIFY(s.load("const app = { echo(a, b) { return {a: a, b: b, f: function () {}}; },"
                       " none() {}, big() { return 'x'.repeat(2 * 1024 * 1024); } };"));
        const QJsonValue r = *s.call("echo", {QJsonObject{{"n", 3}}, QJsonArray{1, "deux"}});
        QCOMPARE(r.toObject().value("a").toObject().value("n").toInt(), 3);
        QCOMPARE(r.toObject().value("b").toArray().at(1).toString(), QString("deux"));
        QVERIFY(!r.toObject().contains("f"));
        QVERIFY(s.call("none")->isNull());
        QVERIFY(!s.call("big"));
        QVERIFY(s.error().contains("trop grand"));
    }

    // Contexte : figé, empreinte calculée par l'application, ressources du paquet
    void contextHelpers()
    {
        Script s;
        s.setContext({{"seed", "conversation"}}, {{"mots.txt", "UN DEUX"}});
        QCOMPARE(eval(s, "ctx.seed").toString(), QString("conversation"));
        QCOMPARE(eval(s, "ctx.hash('abc\\u0000é')").toString(),
                 QString::fromLatin1(
                     QCryptographicHash::hash(QByteArray("abc\0", 4) + "é", QCryptographicHash::Sha256).toHex()));
        QCOMPARE(eval(s, "ctx.asset('mots.txt')").toString(), QString("UN DEUX"));
        QCOMPARE(eval(s, "ctx.asset('absent')").toString(), QString());
        QCOMPARE(eval(s, "(() => { try { ctx.seed = 'x'; } catch (e) { return 'figé'; } return ctx.seed; })()").toString(),
                 QString("figé"));
        QCOMPARE(eval(s, "typeof ctx.hash.deleteLater").toString(), QString("undefined"));
    }

    void builtInPackage()
    {
        QString error;
        const std::optional<Package> p = Package::builtIn("lettro", &error);
        QVERIFY2(p, qPrintable(error));
        QCOMPARE(p->id, QString("lettro"));
        QCOMPARE(p->kind, QString("daily"));
        QCOMPARE(p->api, Package::Api);
        QVERIFY(p->source.contains("const app"));
        // La liste de mots ne doit jamais changer (le mot du jour en dépend) : figée
        const QStringList words = QString::fromUtf8(p->assets.value("words.txt")).split(' ', Qt::SkipEmptyParts);
        QCOMPARE(words.size(), 804);
        QCOMPARE(digest(words.join(' ').trimmed()), QString("082caffcb4e5362a"));
        QVERIFY(!Package::builtIn("absent", &error));
        QVERIFY(error.contains("manifest"));
    }

    // Nom et description du manifeste : un texte, ou un texte par langue (celle de l'interface, sinon l'anglais,
    // sinon le premier code dans l'ordre alphabétique)
    void manifestTextsByLanguage()
    {
        const QJsonObject both{{"fr", "Démineur"}, {"en", "Minesweeper"}};
        QCOMPARE(Package::localized(QJsonValue("Démineur"), "en"), QString("Démineur"));
        QCOMPARE(Package::localized(both, "fr"), QString("Démineur"));
        QCOMPARE(Package::localized(both, "en"), QString("Minesweeper"));
        QCOMPARE(Package::localized(both, "de"), QString("Minesweeper"));
        QCOMPARE(Package::localized(QJsonObject{{"it", "Campo minato"}, {"de", "Minensuche"}}, "fr"),
                 QString("Minensuche"));
        // Codes invalides, textes vides ou qui n'en sont pas : ignorés
        QCOMPARE(Package::localized(QJsonObject{{"fr", "  "}, {"EN", "x"}, {"de", 3}, {"it", "Campo minato"}}, "fr"),
                 QString("Campo minato"));
        QVERIFY(Package::localized(QJsonObject{{"fr", ""}, {"english", "x"}}, "fr").isEmpty());
        QVERIFY(Package::localized(QJsonValue(3), "fr").isEmpty());

        // Lu dans la langue de l'interface au chargement du paquet (rendue même si une comparaison échoue)
        {
            const DefaultLocale english(QLocale(QLocale::English, QLocale::UnitedStates));
            QCOMPARE(Package::builtIn("mines")->name, QString("Minesweeper"));
            QCOMPARE(Package::builtIn("lettro")->description, QString("The word of the day"));
        }
        QCOMPARE(Package::builtIn("mines")->name, QString("Démineur"));
        QCOMPARE(Package::builtIn("lettro")->description, QString("Le mot du jour"));
        {
            const DefaultLocale german(QLocale(QLocale::German, QLocale::Germany));
            QCOMPARE(Package::builtIn("mines")->name, QString("Minesweeper"));
        }

        // Un nom sans aucun texte utilisable : manifeste incomplet
        QMap<QString, QByteArray> files = Package::filesOf(":/apps/mines");
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("name", QJsonObject{{"fr", " "}});
        files.insert("manifest.json", QJsonDocument(m).toJson());
        QString error;
        QVERIFY(!Package::fromFiles(files, &error));
        QVERIFY2(error.contains("incomplet"), qPrintable(error));
    }

    // Les textes du manifeste tels qu'ils s'affichent : ni contrôle (séquences d'échappement dans un terminal), ni
    // mise en forme bidirectionnelle (un nom qui retournerait l'auteur ou l'empreinte affichés après lui), sur une ligne
    void manifestTextsAreDisplayable()
    {
        QCOMPARE(Package::displayText(QString::fromUtf8("Mines\u202E\u2066 plus\u2069\u200F"), 60), QString("Mines plus"));
        QCOMPARE(Package::displayText("\x1b]0;titre\x07Mines\r\n\tplus\x7f\u0085 ", 60), QString("]0;titreMines plus"));
        QCOMPARE(Package::displayText(QString::fromUtf8("a\u2028b\u2029  c"), 60), QString("a b c"));
        QCOMPARE(Package::displayText(QString::fromUtf8("💣💣"), 3), QString::fromUtf8("💣")); // pas de moitié d'émoji
        QCOMPARE(Package::displayText(QString::fromUtf8("💣💣"), 4), QString::fromUtf8("💣💣"));

        QMap<QString, QByteArray> files = Package::filesOf(":/apps/mines");
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("name", QJsonObject{{"fr", QString::fromUtf8("Mines\u202Eulp")}, {"en", QString::fromUtf8("Mines\u202Eulp")}});
        m.insert("icon", "\x1b[31m💣");
        m.insert("description", "Une ligne\nune autre\x1b[2J");
        files.insert("manifest.json", QJsonDocument(m).toJson());
        const std::optional<Package> p = Package::fromFiles(files);
        QVERIFY(p);
        QCOMPARE(p->name, QString("Minesulp"));
        QCOMPARE(p->icon, QString::fromUtf8("[31m💣"));
        QCOMPARE(p->description, QString("Une ligne une autre[2J"));

        // Un chemin refusé, cité dans l'erreur, l'est nettoyé lui aussi
        files.insert("assets/x\x1b[2J\u202E", "x");
        QString error;
        QVERIFY(!Package::fromFiles(files, &error));
        QVERIFY2(error.contains("assets/x[2J") && !error.contains(QChar(0x1b)) && !error.contains(QChar(0x202E)),
                 qPrintable(error));
    }

    // Les règles de Lettro, figées (elles ont été celles du C++ des premières versions, mot pour mot et verdict pour
    // verdict) : le mot de chaque jour dans chaque conversation (liste parcourue en entier, et au-delà), et le
    // jugement des résultats publiés, valables ou non
    void lettroPackageRules()
    {
        const Package package = *Package::builtIn("lettro");
        QStringList drawn;
        for (const QString group : {"conversation", "0123456789abcdef", "é"}) {
            ScriptRules js(package, group);
            const QDate start(2025, 12, 1);
            for (int i = 0; i < 900; ++i)
                drawn << js.dayData(start.addDays(i)).toObject().value("word").toString();
        }
        QCOMPARE(drawn.first(), QString("SAULE"));
        QCOMPARE(digest(drawn.join(' ')), QString("9ecfa91dabaabff6"));

        // Données du jour calculées dans un autre fil (moteur à lui), puis rangées : les mêmes
        ScriptRules worker(package, "conversation");
        const QDate christmas(2026, 12, 25);
        QJsonValue data;
        QThread *thread = QThread::create([&] { data = worker.compute(christmas, nullptr); });
        thread->start();
        QVERIFY(thread->wait(10000));
        delete thread;
        QVERIFY(!worker.ready(christmas));
        worker.install(christmas, data);
        QVERIFY(worker.ready(christmas));
        QCOMPARE(worker.dayData(christmas).toObject().value("word").toString(),
                 ScriptRules(package, "conversation").dayData(christmas).toObject().value("word").toString());

        // Paquet qui ne se charge pas : aucun résultat ne compte, et on sait pourquoi
        Package broken = package;
        broken.source = "const app = {";
        ScriptRules bad(broken, "conversation");
        QVERIFY(!bad.check(christmas, "5000;ABCDE"));
        QVERIFY(!bad.error().isEmpty());

        ScriptRules js(package, "conversation");
        const QDate day(2026, 12, 2);
        const QString word = js.dayData(day).toObject().value("word").toString();
        const QStringList words = QString::fromUtf8(package.assets.value("words.txt")).split(' ', Qt::SkipEmptyParts);
        const QString other = words.at(0) == word ? words.at(1) : words.at(0);
        QStringList payloads;
        const QString nul(QChar(0));
        for (const QString &ms : {QString("5000"), QString(" 5000"), QString("5000 "), QString("\t5000\n"),
                                  QString("+5000"), QString("-5"), QString("0"), QString("007"), QString("+-5"),
                                  QString("5 0"), QString("\u00a05000"), QString("\u20285000"), QString("\u22125"),
                                  QString("5e3"), QString(), QString("abc"), QString("5000") + nul + "x",
                                  QString("5000 ") + nul, nul + "5000", QString("999999999999999999"),
                                  QString("9223372036854775807"), QString("99999999999999999999")})
            for (const QStringList &guesses :
                 {QStringList{word}, QStringList{other, word}, QStringList{other, other, other, other, other, other},
                  QStringList{other, other, other, other, other, word}, QStringList{word, other},
                  QStringList{other}, QStringList{word.toLower()}, QStringList{"ÉCOLE"}, QStringList{""},
                  QStringList{"", "", "", "", "", ""}, QStringList{other, other, other, other, other, other, word},
                  QStringList{word + "S"}, QStringList{" " + word}})
                payloads << ms + ';' + guesses.join(',');
        payloads << "" << ";" << word << "5000;" + word + ";x" << "5000," + word;
        QCOMPARE(verdicts(js, day, payloads), QString("25 246880fd902b0dd2"));
    }

    // L'interface du paquet Lettro, comme l'ancienne grille : saisie (accents ignorés, 5 lettres, mots inconnus
    // refusés), partie gardée tant qu'elle n'est pas finie, finie au mot ou au 6e essai, puis figée ; la scène colore
    // la grille et le clavier
    void lettroPackageInterface()
    {
        const Package package = *Package::builtIn("lettro");
        Script s;
        QVERIFY(s.load(package.source));
        s.setContext({{"seed", "conversation"}, {"lang", "fr"}}, package.assets);
        s.setWordCheck([](const QString &w) { return w != "ZZZZZ"; });
        const QJsonObject data{{"word", "ECOLE"}};
        QJsonObject view = s.call("start", {data, ""})->toObject();
        QStringList hints;
        QString saved = "-";
        bool done = false;
        auto send = [&](const QJsonObject &event) {
            const QJsonObject r = s.call("input", {data, view, event})->toObject();
            view = r.value("view").toObject();
            if (r.contains("hint"))
                hints << r.value("hint").toString();
            if (r.contains("save"))
                saved = r.value("save").toString();
            done = r.value("done").toBool();
        };
        auto type = [&](const QString &text) {
            for (const QChar c : text)
                send({{"key", ""}, {"text", QString(c)}});
        };
        auto guesses = [&] {
            QStringList out;
            for (const QJsonValue &g : view.value("guesses").toArray())
                out << g.toString();
            return out;
        };

        type("arb");
        send({{"key", "Enter"}});
        QCOMPARE(hints, QStringList({"Il faut 5 lettres."}));
        type("re");
        type("z"); // la 6e lettre est ignorée
        QCOMPARE(view.value("current").toString(), QString("ARBRE"));
        send({{"click", "enter"}});
        QCOMPARE(guesses(), QStringList({"ARBRE"}));
        QCOMPARE(saved, QString("ARBRE")); // partie en cours : à garder
        type("zzzzz");
        send({{"key", "Enter"}});
        QCOMPARE(hints.size(), 2);
        QVERIFY(hints.last().contains("ZZZZZ")); // pas dans le dictionnaire
        for (int i = 0; i < 5; ++i)
            send({{"click", "back"}});
        QVERIFY(view.value("current").toString().isEmpty());
        send({{"click", "key:E"}});
        type("cOlÉ");
        send({{"key", "Enter"}});
        QVERIFY(done);
        QCOMPARE(guesses(), QStringList({"ARBRE", "ECOLE"}));
        QCOMPARE(saved, QString()); // finie : plus rien à garder
        QVERIFY(view.value("readOnly").toBool());
        type("terre"); // finie : plus rien ne bouge
        QVERIFY(view.value("current").toString().isEmpty());

        // Le résultat publié est valable pour les règles du même paquet
        const QString payload = s.call("result", {data, view, 4200})->toString();
        QCOMPARE(payload, QString("4200;ARBRE,ECOLE"));
        const QJsonObject score = s.call("check", {data, payload})->toObject();
        QVERIFY(score.value("solved").toBool());
        QCOMPARE(score.value("rank").toInt(), 2);

        // Scène : ARBRE face à ECOLE (seul le E final est bien placé), clavier coloré, une touche par lettre
        const QJsonObject scene = s.call("render", {data, view})->toObject();
        QCOMPARE(scene.value("size").toArray(), QJsonArray({380, 560}));
        QHash<QString, QString> keyFill;
        QStringList cells;
        for (const QJsonValue &v : scene.value("items").toArray()) {
            const QJsonObject item = v.toObject();
            if (item.contains("id"))
                keyFill.insert(item.value("id").toString(), item.value("fill").toString());
            else if (cells.size() < 10)
                cells << item.value("fill").toString();
        }
        QCOMPARE(cells, QStringList({"absent", "absent", "absent", "absent", "correct", "correct", "correct",
                                     "correct", "correct", "correct"}));
        QCOMPARE(keyFill.value("key:E"), QString("correct"));
        QCOMPARE(keyFill.value("key:A"), QString("absent"));
        QCOMPARE(keyFill.value("key:Z"), QString("key"));
        QCOMPARE(keyFill.size(), 26 + 2); // lettres, Entrée, Effacer

        // Partie publiée : relue, figée ; partie gardée : reprise (sauf si elle contient le mot)
        view = s.call("played", {data, payload})->toObject();
        QCOMPARE(guesses(), QStringList({"ARBRE", "ECOLE"}));
        QVERIFY(view.value("readOnly").toBool());
        view = s.call("start", {data, "ARBRE,xx,TERRE"})->toObject();
        QCOMPARE(guesses(), QStringList({"ARBRE", "TERRE"}));
        view = s.call("start", {data, "ARBRE,ECOLE"})->toObject();
        QVERIFY(guesses().isEmpty());

        // Six essais manqués : finie aussi ; en anglais, les messages suivent
        for (int i = 0; i < 6; ++i) {
            type("arbre");
            send({{"key", "Enter"}});
        }
        QVERIFY(done);
        QCOMPARE(guesses().size(), 6);
        s.setContext({{"seed", "conversation"}, {"lang", "en"}}, package.assets);
        view = s.call("start", {data, ""})->toObject();
        send({{"key", "Enter"}});
        QCOMPARE(hints.last(), QString("5 letters, please."));
    }

    // Les règles de Haze, figées (celles du C++ des premières versions : graine, chemin, murs, numéros réduits au
    // nécessaire ; même jugement des résultats publiés) ; la grille est calculée en un temps raisonnable
    void hazePackageRules()
    {
        const Package package = *Package::builtIn("haze");
        QCOMPARE(package.kind, QString("daily"));
        QStringList grids;
        for (const QString group : {"conversation", "0123456789abcdef"}) {
            ScriptRules js(package, group);
            for (int i = 0; i < 6; ++i) {
                const QDate day = QDate(2026, 12, 1).addDays(i * 7);
                QElapsedTimer timer;
                timer.start();
                const QJsonObject grid = js.dayData(day).toObject();
                QVERIFY2(js.error().isEmpty(), qPrintable(js.error()));
                QVERIFY(timer.elapsed() < ScriptRules::DayBudgetMs);
                grids << QString::fromUtf8(QJsonDocument(grid).toJson(QJsonDocument::Compact));
            }
        }
        QCOMPARE(digest(grids.join('\n')), QString("0230ae3bccbcd6ec"));

        ScriptRules js(package, "conversation");
        const QDate day(2026, 12, 2);
        QVector<int> solution;
        for (const QJsonValue &v : js.dayData(day).toObject().value("solution").toArray())
            solution << v.toInt();
        auto join = [](const QVector<int> &path) {
            QStringList out;
            for (int c : path)
                out << QString::number(c);
            return out.join(',');
        };
        QVector<int> reversed(solution.rbegin(), solution.rend()), swapped = solution;
        std::swap(swapped[3], swapped[4]);
        QStringList payloads;
        for (const QString &ms : {QString("61000"), QString(" 61000"), QString("+61000"), QString("-5"), QString()})
            for (const QString &path : {join(solution), join(reversed), join(swapped), join(solution.mid(1)),
                                        join(solution) + ",0", join(solution).replace(",", ", "), QString("1,2,x"),
                                        QString()})
                payloads << ms + ';' + path;
        payloads << "" << join(solution) << "61000;" + join(solution) + ";1";
        QCOMPARE(verdicts(js, day, payloads), QString("2 aeb259d3f4a9ef50"));
    }

    // L'interface du paquet Haze, comme l'ancienne grille : départ sur le 1, de case voisine en case voisine, retour
    // en arrière, raccourci au clic, recommencer ; résolue, elle se fige ; la scène dessine chemin, murs et numéros
    void hazePackageInterface()
    {
        const Package package = *Package::builtIn("haze");
        Script s;
        QVERIFY(s.load(package.source));
        s.setContext({{"seed", "conversation"}, {"lang", "fr"}}, package.assets);
        QJsonObject data = ScriptRules(package, "conversation").dayData(QDate(2026, 12, 9)).toObject();
        QVector<int> solution;
        for (const QJsonValue &v : data.take("solution").toArray()) // la fenêtre ne la voit pas
            solution << v.toInt();
        int lastNumber = 0;
        for (const QJsonValue &v : data.value("numbers").toArray())
            lastNumber = std::max(lastNumber, v.toInt());
        const int cells = data.value("size").toInt() * data.value("size").toInt();
        QJsonObject view = s.call("start", {data, ""})->toObject();
        bool done = false;
        auto send = [&](const QJsonObject &event) {
            const QJsonObject r = s.call("input", {data, view, event})->toObject();
            view = r.value("view").toObject();
            done = r.value("done").toBool();
        };
        auto path = [&] {
            QVector<int> out;
            for (const QJsonValue &c : view.value("path").toArray())
                out << c.toInt();
            return out;
        };
        auto press = [&](int from, int to) {
            const int d = to - from;
            send({{"key", d == 1 ? "ArrowRight" : d == -1 ? "ArrowLeft" : d > 0 ? "ArrowDown" : "ArrowUp"}});
        };
        send({{"key", "ArrowRight"}}); // première flèche : départ sur le 1
        QCOMPARE(path(), QVector<int>({solution.first()}));
        for (int i = 1; i < 5; ++i)
            press(solution[i - 1], solution[i]);
        QCOMPARE(path().size(), 5);
        send({{"key", "Backspace"}});
        QCOMPARE(path().size(), 4);
        press(solution[3], solution[2]); // retour sur l'avant-dernière : effacée
        QCOMPARE(path().size(), 3);
        send({{"click", QString("cell:%1").arg(solution[1])}}); // clic sur le chemin : raccourci
        QCOMPARE(path().size(), 2);
        send({{"drag", QString("cell:%1").arg(solution[2])}});
        send({{"drag", QString("cell:%1").arg(solution[2])}}); // la même : rien
        QCOMPARE(path().size(), 3);
        send({{"click", QString("cell:%1").arg(solution[0])}}); // le 1 : raccourci à lui seul
        QCOMPARE(path().size(), 1);
        send({{"action", "restart"}});
        QVERIFY(path().isEmpty());
        send({{"drag", QString("cell:%1").arg(solution[5])}}); // hors du 1 : on ne part pas
        QVERIFY(path().isEmpty());
        for (int i = 0; i < solution.size(); ++i)
            send({{i ? "drag" : "click", QString("cell:%1").arg(solution[i])}});
        QVERIFY(done);
        QCOMPARE(path(), solution);
        QVERIFY(view.value("solved").toBool() && view.value("readOnly").toBool());
        send({{"key", "Backspace"}}); // résolue : plus rien ne bouge
        QCOMPARE(path(), solution);
        const QString payload = s.call("result", {data, view, 61000})->toString();
        QVERIFY(payload.startsWith("61000;"));
        QVERIFY(s.call("check", {data, payload})->toObject().value("solved").toBool());

        // Scène : une case cliquable par case, le chemin en un trait, un disque par numéro
        const QJsonObject scene = s.call("render", {data, view})->toObject();
        int clickable = 0, paths = 0, discs = 0;
        for (const QJsonValue &v : scene.value("items").toArray()) {
            const QJsonObject item = v.toObject();
            clickable += item.value("id").toString().startsWith("cell:");
            paths += item.contains("path") && item.value("path").toArray().size() == solution.size();
            discs += item.contains("circle");
        }
        QCOMPARE(clickable, cells);
        QCOMPARE(paths, 1);
        QCOMPARE(discs, lastNumber);

        // Déjà jouée : relue, figée
        view = s.call("played", {data, payload})->toObject();
        QCOMPARE(path(), solution);
        QVERIFY(view.value("readOnly").toBool());
    }

    // Cases couvertes par une pièce de Casa (forme : point, domino, S, L de trois carrés, T, P, L de quatre carrés ; pose : [rotation,
    // taille, case du coin en haut à gauche]), recalculées ici sans le paquet : quarts de tour dans le sens des
    // aiguilles d'une montre ; vide si elle sort du plateau (6×6)
    static QVector<int> casaCells(int shape, const QJsonArray &placement)
    {
        static const QVector<QVector<QPoint>> shapes{ // (ligne, colonne)
            {{0, 0}}, {{0, 0}, {1, 0}}, {{0, 1}, {1, 0}, {1, 1}, {2, 0}}, {{0, 0}, {0, 1}, {1, 0}},
            {{0, 0}, {1, 0}, {1, 1}, {2, 0}}, {{0, 0}, {1, 0}, {1, 1}, {2, 0}, {2, 1}}, {{0, 0}, {1, 0}, {2, 0}, {2, 1}}};
        QVector<QPoint> squares = shapes.at(shape);
        for (int r = 0; r < placement.at(0).toInt(); ++r) {
            int rows = 0;
            for (const QPoint &p : squares)
                rows = std::max(rows, p.x());
            for (QPoint &p : squares)
                p = QPoint(p.y(), rows - p.x());
        }
        const int k = placement.at(1).toInt(), cell = placement.at(2).toInt();
        QVector<int> out;
        for (const QPoint &p : squares)
            for (int dr = 0; dr < k; ++dr)
                for (int dc = 0; dc < k; ++dc) {
                    const int row = cell / 6 + p.x() * k + dr, col = cell % 6 + p.y() * k + dc;
                    if (row >= 6 || col >= 6)
                        return {};
                    out << row * 6 + col;
                }
        return out;
    }

    // Les règles de Casa, figées : plateau tiré (cases mortes, pièces, pavage), jugement des résultats publiés.
    // Chaque plateau a son pavage : toutes les cases libres, une fois chacune
    void casaPackageRules()
    {
        const Package package = *Package::builtIn("casa");
        QCOMPARE(package.kind, QString("daily"));
        QStringList boards;
        for (const QString group : {"conversation", "0123456789abcdef"}) {
            ScriptRules js(package, group);
            for (int i = 0; i < 30; ++i) {
                const QJsonObject board = js.dayData(QDate(2026, 12, 1).addDays(i * 3)).toObject();
                QVERIFY2(js.error().isEmpty(), qPrintable(js.error()));
                boards << QString::fromUtf8(QJsonDocument(board).toJson(QJsonDocument::Compact));
                const QJsonArray pieces = board.value("pieces").toArray(), solution = board.value("solution").toArray();
                QCOMPARE(board.value("size").toInt(), 6);
                QCOMPARE(pieces.size(), solution.size());
                QVERIFY(pieces.size() >= 6 && pieces.size() <= 9);
                QSet<int> covered;
                for (const QJsonValue &c : board.value("dead").toArray())
                    covered.insert(c.toInt());
                const int dead = covered.size();
                QVERIFY(dead >= 3 && dead <= 7);
                QVERIFY(board.value("dead").toArray().size() == dead);
                int big = 0, bigCells = 0, points = 0;
                for (int p = 0; p < pieces.size(); ++p) {
                    big += solution.at(p).toArray().at(1).toInt() == 2;
                    if (solution.at(p).toArray().at(1).toInt() == 2)
                        bigCells += casaCells(pieces.at(p).toInt(), solution.at(p).toArray()).size();
                    points += pieces.at(p).toInt() == 0 && solution.at(p).toArray().at(1).toInt() == 1;
                    for (int c : casaCells(pieces.at(p).toInt(), solution.at(p).toArray())) {
                        QVERIFY(!covered.contains(c));
                        covered.insert(c);
                    }
                }
                QCOMPARE(covered.size(), 36);
                QVERIFY(big >= 1 && big <= 2 && bigCells <= 16);
                QVERIFY(points <= 1);
                QMap<int, int> perShape; // une même forme deux fois au plus
                for (const QJsonValue &shape : pieces)
                    QVERIFY(++perShape[shape.toInt()] <= 2);
            }
        }
        QCOMPARE(digest(boards.join('\n')), QString("32dde2e8454afd29"));

        ScriptRules js(package, "conversation");
        const QDate day(2026, 12, 2);
        const QJsonObject board = js.dayData(day).toObject();
        const QJsonArray solution = board.value("solution").toArray();
        auto join = [](const QJsonArray &placements) {
            QStringList out;
            for (const QJsonValue &p : placements)
                for (const QJsonValue &n : p.toArray())
                    out << QString::number(n.toInt());
            return out.join(',');
        };
        QJsonArray turned = solution, swapped = solution, small = solution, shorter = solution;
        QJsonArray first = turned.at(0).toArray();
        first[0] = (first.at(0).toInt() + 1) % 4;
        turned[0] = first;
        swapped[0] = solution.at(1);
        swapped[1] = solution.at(0); // pièces échangées : formes à la mauvaise place (ou pas, si identiques)
        for (int p = 0; p < small.size(); ++p) {
            QJsonArray a = small.at(p).toArray();
            a[1] = 1;
            small[p] = a;
        }
        shorter.removeLast();
        QStringList payloads;
        for (const QString &ms : {QString("61000"), QString(" 61000"), QString("+61000"), QString("-5"), QString()})
            for (const QString &placements : {join(solution), join(turned), join(swapped), join(small), join(shorter),
                                              join(solution) + ",0", join(solution).replace(",", ", "),
                                              QString("1,2,x"), QString()})
                payloads << ms + ';' + placements;
        payloads << "" << join(solution) << "61000;" + join(solution) + ";1";
        QCOMPARE(verdicts(js, day, payloads), QString("2 0daa8e5336ecce3a"));
    }

    // L'interface du paquet Casa : choisir une pièce, la tourner, l'agrandir, la poser d'un clic (centrée sur la case),
    // la reprendre, la déplacer au clavier ou en glissant ; posées toutes à leur place, la partie se fige et se publie
    void casaPackageInterface()
    {
        const Package package = *Package::builtIn("casa");
        Script s;
        QVERIFY(s.load(package.source));
        s.setContext({{"seed", "conversation"}, {"lang", "fr"}}, package.assets);
        QJsonObject data = ScriptRules(package, "conversation").dayData(QDate(2026, 12, 9)).toObject();
        const QJsonArray solution = data.take("solution").toArray();
        const QJsonArray pieces = data.value("pieces").toArray();
        QJsonObject view = s.call("start", {data, ""})->toObject();
        bool done = false;
        QString hint;
        auto send = [&](const QJsonObject &event) {
            const QJsonObject r = s.call("input", {data, view, event})->toObject();
            view = r.value("view").toObject();
            done = r.value("done").toBool();
            hint = r.value("hint").toString();
        };
        auto piece = [&](int i) { return view.value("pieces").toArray().at(i).toObject(); };
        auto buttons = [&] {
            QStringList out;
            for (const QJsonValue &b : s.call("buttons", {data, view})->toArray())
                out << b.toObject().value("label").toString() + (b.toObject().value("enabled").toBool() ? "+" : "-");
            return out.join(' ');
        };
        // Centre (en cases) d'une pose : la case cliquée pour l'y mettre
        auto centerCell = [&](int i, const QJsonArray &placement) {
            const QVector<int> cells = casaCells(pieces.at(i).toInt(), placement);
            double r = 0, c = 0;
            for (int x : cells) {
                r += x / 6 + 0.5;
                c += x % 6 + 0.5;
            }
            return int(r / cells.size()) * 6 + int(c / cells.size());
        };
        QCOMPARE(buttons(), QString("Tourner- Agrandir- Recommencer-"));
        send({{"click", "cell:0"}}); // aucune pièce choisie : rien
        QCOMPARE(piece(0).value("cell").toInt(), -1);
        send({{"click", "piece:0"}});
        QCOMPARE(view.value("sel").toInt(), 0);
        QCOMPARE(buttons(), QString("Tourner+ Agrandir+ Recommencer-"));
        send({{"click", "piece:0"}}); // recliquée : lâchée
        QCOMPARE(view.value("sel").toInt(), -1);
        send({{"click", "piece:0"}});
        send({{"action", "turn"}});
        send({{"key", "r"}});
        QCOMPARE(piece(0).value("rot").toInt(), 2);
        send({{"action", "size"}});
        QCOMPARE(piece(0).value("k").toInt(), 2);
        QCOMPARE(buttons(), QString("Tourner+ Réduire+ Recommencer+"));
        send({{"key", "-"}});
        QCOMPARE(piece(0).value("k").toInt(), 1);
        send({{"action", "restart"}});
        QCOMPARE(piece(0).value("rot").toInt(), 0);
        QCOMPARE(view.value("sel").toInt(), -1);

        // Posée, reprise d'un clic sur la grille, déplacée aux flèches, retirée
        const int free = 36 - data.value("dead").toArray().size();
        send({{"click", "piece:0"}});
        const QJsonArray target = solution.at(0).toArray();
        if (target.at(1).toInt() == 2)
            send({{"action", "size"}});
        for (int r = 0; r < target.at(0).toInt(); ++r)
            send({{"action", "turn"}});
        send({{"click", QString("cell:%1").arg(centerCell(0, target))}});
        QCOMPARE(piece(0).value("cell").toInt(), target.at(2).toInt());
        QCOMPARE(hint, QString("%1 cases à couvrir").arg(free - casaCells(pieces.at(0).toInt(), target).size()));
        send({{"click", QString("cell:%1").arg(centerCell(0, target))}}); // sur elle : reprise
        QCOMPARE(view.value("sel").toInt(), 0);
        QCOMPARE(piece(0).value("cell").toInt(), -1);
        QCOMPARE(hint, QString("%1 cases à couvrir").arg(free));
        send({{"drag", QString("cell:%1").arg(centerCell(0, target))}}); // glissée : elle suit
        QCOMPARE(piece(0).value("cell").toInt(), target.at(2).toInt());
        send({{"key", "Backspace"}});
        QCOMPARE(piece(0).value("cell").toInt(), -1);
        send({{"key", "Escape"}});
        QCOMPARE(view.value("sel").toInt(), -1);
        send({{"action", "restart"}}); // orientation et taille d'origine

        // Toutes à leur place : la dernière pose termine la partie
        for (int i = 0; i < solution.size(); ++i) {
            const QJsonArray p = solution.at(i).toArray();
            send({{"click", QString("piece:%1").arg(i)}});
            QCOMPARE(view.value("sel").toInt(), i);
            if (p.at(1).toInt() == 2)
                send({{"action", "size"}});
            for (int r = 0; r < p.at(0).toInt(); ++r)
                send({{"action", "turn"}});
            // Deux poses se valent parfois (centre entre deux cases) : mal posée, la pièce est reprise d'un clic et
            // essayée sur sa case suivante ; à défaut, posée sur la première, elle est poussée aux flèches
            const QVector<int> cells = casaCells(pieces.at(i).toInt(), p);
            for (int c : cells) {
                send({{"click", QString("cell:%1").arg(c)}});
                if (piece(i).value("cell").toInt() == p.at(2).toInt())
                    break;
                if (piece(i).value("cell").toInt() >= 0)
                    send({{"click", QString("cell:%1").arg(c)}});
            }
            if (piece(i).value("cell").toInt() != p.at(2).toInt()) {
                send({{"click", QString("cell:%1").arg(cells.first())}});
                const int at = piece(i).value("cell").toInt(), to = p.at(2).toInt();
                QVERIFY(at >= 0);
                for (int d = at / 6; d != to / 6; d += d < to / 6 ? 1 : -1)
                    send({{"key", d < to / 6 ? "ArrowDown" : "ArrowUp"}});
                for (int d = at % 6; d != to % 6; d += d < to % 6 ? 1 : -1)
                    send({{"key", d < to % 6 ? "ArrowRight" : "ArrowLeft"}});
            }
            QCOMPARE(piece(i).value("cell").toInt(), p.at(2).toInt());
            QCOMPARE(done, i == solution.size() - 1);
        }
        QVERIFY(view.value("solved").toBool() && view.value("readOnly").toBool());
        QCOMPARE(buttons(), QString("Tourner- Agrandir- Recommencer-"));
        send({{"click", "piece:0"}}); // résolue : plus rien ne bouge
        QCOMPARE(piece(0).value("cell").toInt(), solution.at(0).toArray().at(2).toInt());
        const QString payload = s.call("result", {data, view, 61000})->toString();
        QVERIFY(payload.startsWith("61000;"));
        QVERIFY(s.call("check", {data, payload})->toObject().value("solved").toBool());

        // Scène : une case cliquable par case de la grille et par pièce
        const QJsonObject scene = s.call("render", {data, view})->toObject();
        int cells = 0, tray = 0;
        for (const QJsonValue &v : scene.value("items").toArray()) {
            cells += v.toObject().value("id").toString().startsWith("cell:");
            tray += v.toObject().value("id").toString().startsWith("piece:");
        }
        QCOMPARE(cells, 36);
        QCOMPARE(tray, pieces.size());

        // Déjà jouée : relue, figée ; un résultat abîmé ne pose rien
        view = s.call("played", {data, payload})->toObject();
        QCOMPARE(piece(0).value("cell").toInt(), solution.at(0).toArray().at(2).toInt());
        QVERIFY(view.value("readOnly").toBool() && view.value("solved").toBool());
        view = s.call("played", {data, "1;2"})->toObject();
        QCOMPARE(piece(0).value("cell").toInt(), -1);
        QVERIFY(view.value("readOnly").toBool());
    }

    // Les flèches de Filo, recalculées ici sans le paquet. Une flèche : ses cases de la queue à la tête (20×20, ligne par
    // ligne), sa tête pointant dans le sens de son dernier pas. Rend la première flèche sur la route de la flèche i
    // parmi celles qui restent, -1 si elle peut sortir.
    static int filoBlocker(const QJsonArray &arrows, const QVector<bool> &removed, int i)
    {
        QVector<int> owner(FiloCells, -1);
        for (int a = 0; a < arrows.size(); ++a)
            if (!removed[a])
                for (const QJsonValue &c : arrows.at(a).toArray())
                    owner[c.toInt()] = a;
        const QJsonArray cells = arrows.at(i).toArray();
        const int head = cells.last().toInt(), prev = cells.at(cells.size() - 2).toInt();
        const int dr = head / FiloSize - prev / FiloSize, dc = head % FiloSize - prev % FiloSize;
        for (int r = head / FiloSize + dr, c = head % FiloSize + dc; r >= 0 && r < FiloSize && c >= 0 && c < FiloSize;
             r += dr, c += dc)
            if (owner[r * FiloSize + c] >= 0 && owner[r * FiloSize + c] != i)
                return owner[r * FiloSize + c];
        return -1;
    }

    // Un ordre qui vide la grille de Filo : la première flèche libre, tant qu'il en reste ; vide si l'on reste coincé
    static QVector<int> filoSolution(const QJsonArray &arrows)
    {
        QVector<bool> removed(arrows.size(), false);
        QVector<int> order;
        while (order.size() < arrows.size()) {
            int free = -1;
            for (int i = 0; i < arrows.size() && free < 0; ++i)
                if (!removed[i] && filoBlocker(arrows, removed, i) < 0)
                    free = i;
            if (free < 0)
                return {};
            removed[free] = true;
            order << free;
        }
        return order;
    }

    static QString joined(const QVector<int> &numbers)
    {
        QStringList out;
        for (int n : numbers)
            out << QString::number(n);
        return out.join(',');
    }

    // Les grilles de Filo, figées : chaque flèche est faite de cases voisines, aucune case n'est prise deux fois, la
    // grille est presque pleine, quatorze flèches au plus sortent d'emblée, et elle se vide en sept vagues au moins
    // (vérifié ici, sans le paquet). Jugement des résultats publiés : cœurs perdus
    // comptés, partie finie seulement
    void filoPackageRules()
    {
        const Package package = *Package::builtIn("filo");
        QCOMPARE(package.kind, QString("daily"));
        QStringList grids;
        for (const QString group : {"conversation", "0123456789abcdef"}) {
            ScriptRules js(package, group);
            for (int i = 0; i < 20; ++i) {
                const QJsonObject grid = js.dayData(QDate(2026, 12, 1).addDays(i * 3)).toObject();
                QVERIFY2(js.error().isEmpty(), qPrintable(js.error()));
                grids << QString::fromUtf8(QJsonDocument(grid).toJson(QJsonDocument::Compact));
                QCOMPARE(grid.value("size").toInt(), FiloSize);
                const QJsonArray arrows = grid.value("arrows").toArray();
                QVERIFY(arrows.size() >= 20 && arrows.size() <= 80);
                QSet<int> covered;
                for (const QJsonValue &a : arrows) {
                    const QJsonArray cells = a.toArray();
                    QVERIFY(cells.size() >= 2 && cells.size() <= 16);
                    for (int k = 0; k < cells.size(); ++k) {
                        const int c = cells.at(k).toInt();
                        QVERIFY(c >= 0 && c < FiloCells && !covered.contains(c));
                        covered.insert(c);
                        if (k > 0) {
                            const int p = cells.at(k - 1).toInt();
                            QCOMPARE(std::abs(c / FiloSize - p / FiloSize) + std::abs(c % FiloSize - p % FiloSize), 1);
                        }
                    }
                }
                QVERIFY(covered.size() >= 376);
                int free = 0;
                for (int a = 0; a < arrows.size(); ++a)
                    free += filoBlocker(arrows, QVector<bool>(arrows.size(), false), a) < 0;
                QVERIFY(free >= 1 && free <= 14);
                QCOMPARE(filoSolution(arrows).size(), arrows.size());
                QVector<bool> removed(arrows.size(), false); // vagues : toutes les libres sortent ensemble
                int waves = 0;
                for (int left = arrows.size(); left > 0; ++waves) {
                    QVector<int> wave;
                    for (int a = 0; a < arrows.size(); ++a)
                        if (!removed[a] && filoBlocker(arrows, removed, a) < 0)
                            wave << a;
                    QVERIFY(!wave.isEmpty());
                    for (int a : wave)
                        removed[a] = true;
                    left -= wave.size();
                }
                QVERIFY(waves >= 7);
            }
        }
        QCOMPARE(digest(grids.join('\n')), QString("174ab9b9df78855d"));

        ScriptRules js(package, "conversation");
        const QDate day(2026, 12, 2);
        const QJsonArray arrows = js.dayData(day).toObject().value("arrows").toArray();
        const QVector<int> solution = filoSolution(arrows);
        int blocked = -1; // une flèche bloquée au départ
        for (int a = 0; a < arrows.size() && blocked < 0; ++a)
            if (filoBlocker(arrows, QVector<bool>(arrows.size(), false), a) >= 0)
                blocked = a;
        QVERIFY(blocked >= 0);
        const QString b = QString::number(blocked);
        QStringList payloads;
        for (const QString &ms : {QString("61000"), QString(" 61000"), QString("-5"), QString()})
            for (const QString &taps : {joined(solution),                          // sans faute
                                        b + ',' + joined(solution),                // une ratée
                                        b + ',' + b + ',' + joined(solution),      // deux
                                        b + ',' + b + ',' + b,                     // trois : perdue
                                        b + ',' + b + ',' + b + ',' + joined(solution), // jouée après la fin
                                        joined(solution.mid(1)),                   // pas finie (ou bloquée)
                                        joined(solution) + ',' + QString::number(solution.first()), // déjà sortie
                                        joined(solution).replace(",", ", "), QString("99"), QString("1,x"), QString()})
                payloads << ms + ';' + taps;
        payloads << "" << joined(solution) << "61000;" + joined(solution) + ";1";
        // 0, 1 ou 2 cœurs perdus, perdue au troisième ; chrono négatif laissé au tableau (Daily::Board le refuse)
        QCOMPARE(verdicts(js, day, payloads), QString("8 1c768e8baa7eeb04"));
    }

    // L'interface de Filo : une flèche touchée sort, ou bute (un cœur de moins, elle et sa bloqueuse en couleur) ;
    // partie gardée touche par touche, publiée vidée ou perdue, relue figée
    void filoPackageInterface()
    {
        const Package package = *Package::builtIn("filo");
        Script s;
        QVERIFY(s.load(package.source));
        s.setContext({{"seed", "conversation"}, {"lang", "fr"}}, package.assets);
        const QJsonObject data = ScriptRules(package, "conversation").dayData(QDate(2026, 12, 9)).toObject();
        const QJsonArray arrows = data.value("arrows").toArray();
        const QVector<int> solution = filoSolution(arrows);
        QCOMPARE(solution.size(), arrows.size());
        int blocked = -1;
        for (int a = 0; a < arrows.size() && blocked < 0; ++a)
            if (filoBlocker(arrows, QVector<bool>(arrows.size(), false), a) >= 0)
                blocked = a;
        QVERIFY(blocked >= 0);
        const int blocker = filoBlocker(arrows, QVector<bool>(arrows.size(), false), blocked);

        QJsonObject view = s.call("start", {data, ""})->toObject();
        bool done = false;
        QString hint, save;
        auto tap = [&](int arrow) { // chaque case d'une flèche porte son identifiant
            const QJsonObject r =
                s.call("input", {data, view, QJsonObject{{"click", QString("arrow:%1").arg(arrow)}}})->toObject();
            view = r.value("view").toObject();
            done = r.value("done").toBool();
            hint = r.value("hint").toString();
            save = r.value("save").toString();
        };
        auto scene = [&] { return s.call("render", {data, view})->toObject(); };
        auto render = [&] { return scene().value("items").toArray(); };
        auto ticks = [&] { // l'animation jusqu'au bout : un {tick} tant que la scène en demande ; combien
            int n = 0;
            for (; scene().contains("tick") && n < 100; ++n)
                view = s.call("input", {data, view, QJsonObject{{"tick", true}}})->toObject().value("view").toObject();
            return n;
        };
        auto paths = [&] {
            int n = 0;
            for (const QJsonValue &v : render())
                n += v.toObject().contains("path");
            return n;
        };
        auto touchable = [&] {
            int n = 0;
            for (const QJsonValue &v : render())
                n += v.toObject().value("id").toString().startsWith("arrow:");
            return n;
        };
        auto colored = [&](const QString &color) {
            int n = 0;
            for (const QJsonValue &v : render())
                n += v.toObject().contains("path") && v.toObject().value("stroke").toString() == color;
            return n;
        };
        int cells = 0;
        for (const QJsonValue &a : arrows)
            cells += a.toArray().size();
        QCOMPARE(touchable(), cells); // une case touchable par case de flèche
        QCOMPARE(colored("#d93025"), 0);

        tap(blocked);
        QCOMPARE(view.value("mistakes").toInt(), 1);
        QVERIFY(!done);
        QCOMPARE(save, QString::number(blocked));
        QCOMPARE(hint, QString("%1 flèches · 2 cœurs").arg(arrows.size()));
        QCOMPARE(view.value("last").toObject().value("blocker").toInt(), blocker);
        QCOMPARE(colored("#d93025"), 3); // la ratée (corps et pointe) et sa route
        QCOMPARE(colored("#e37400"), 2); // la bloqueuse
        QCOMPARE(scene().value("tick").toInt(), 50); // elle avance jusqu'à la bloqueuse et revient
        QCOMPARE(ticks(), 8);
        QCOMPARE(colored("#d93025"), 3); // revenue, toujours montrée

        // Partie gardée : reprise telle quelle, une touche impossible tronque
        QJsonObject resumed = s.call("start", {data, save + "," + QString::number(solution.first()) + ",x,0"})->toObject();
        QCOMPARE(resumed.value("taps").toArray().size(), 2);
        QCOMPARE(resumed.value("left").toInt(), arrows.size() - 1);

        const int still = paths();
        tap(solution.first());
        QCOMPARE(paths(), still - 3); // la route ratée en moins : la flèche qui sort est encore là, elle glisse
        QVERIFY(ticks() >= 5);
        QCOMPARE(paths(), still - 5); // sortie
        QCOMPARE(view.value("left").toInt(), arrows.size() - 1);
        QVERIFY(view.value("last").isNull());
        QCOMPARE(colored("#d93025"), 0);
        const QJsonObject before = view;
        tap(solution.first()); // déjà sortie : rien
        QCOMPARE(view, before);
        for (int i = 1; i < solution.size(); ++i)
            tap(solution[i]);
        QVERIFY(done);
        QVERIFY(view.value("solved").toBool() && view.value("readOnly").toBool());
        QCOMPARE(hint, QString("Grille vidée !"));
        QCOMPARE(touchable(), 0);
        QVERIFY(scene().contains("tick")); // la partie est finie (publiée), la dernière flèche sort encore
        for (const QJsonValue &v : render())
            QVERIFY(v.toObject().value("text").toString() != "Bravo !");
        QVERIFY(ticks() > 0);
        bool bravo = false; // dessinée (une scène en erreur n'aurait rien à toucher non plus)
        for (const QJsonValue &v : render())
            bravo = bravo || v.toObject().value("text").toString() == "Bravo !";
        QVERIFY2(bravo, qPrintable(s.error()));
        const QString payload = s.call("result", {data, view, 61000})->toString();
        QVERIFY(payload.startsWith("61000;"));
        const QJsonObject score = s.call("check", {data, payload})->toObject();
        QVERIFY(score.value("solved").toBool());
        QCOMPARE(score.value("rank").toInt(), 1);

        // Déjà jouée : relue, figée
        view = s.call("played", {data, payload})->toObject();
        QVERIFY(view.value("readOnly").toBool() && view.value("solved").toBool());
        QCOMPARE(view.value("mistakes").toInt(), 1);

        // Trois ratées : perdue, publiée
        view = s.call("start", {data, ""})->toObject();
        tap(blocked);
        tap(blocked);
        QVERIFY(!done);
        tap(blocked);
        QVERIFY(done);
        QVERIFY(view.value("lost").toBool() && view.value("readOnly").toBool());
        QCOMPARE(hint, QString("Plus de cœur : partie perdue."));
        const QJsonObject lost =
            s.call("check", {data, s.call("result", {data, view, 5000})->toString()})->toObject();
        QVERIFY(!lost.value("solved").toBool());
        QCOMPARE(lost.value("rank").toInt(), 3);
    }

    // Les groupes de Quatuor : chaque grille tirée a seize mots montrables, un groupe par niveau, et une seule solution
    // (recomptée ici d'après le fichier, sans le paquet) ; les grilles et le jugement des résultats publiés, figés
    void quatuorPackageRules()
    {
        const Package package = *Package::builtIn("quatuor");
        QCOMPARE(package.kind, QString("daily"));
        const QVector<QuatuorGroup> bank = quatuorGroups(package);
        QCOMPARE(bank.size(), 146);
        QMap<int, int> perLevel;
        for (const QuatuorGroup &g : bank) {
            ++perLevel[g.level];
            QVERIFY2(g.words.size() >= 4, qPrintable(g.name));
            for (const QString &w : g.words) {
                QVERIFY2(w.size() <= 11, qPrintable(w));
                QVERIFY2(w == w.toUpper(), qPrintable(w));
                QVERIFY2(quatuorFits(g, w), qPrintable(w));
            }
        }
        QCOMPARE(perLevel.keys(), QList<int>({1, 2, 3, 4}));

        QStringList grids;
        int traps = 0;
        for (const QString group : {"conversation", "0123456789abcdef"}) {
            ScriptRules js(package, group);
            for (int i = 0; i < 40; ++i) {
                const QJsonObject grid = js.dayData(QDate(2026, 12, 1).addDays(i)).toObject();
                QVERIFY2(js.error().isEmpty(), qPrintable(js.error()));
                grids << QString::fromUtf8(QJsonDocument(grid).toJson(QJsonDocument::Compact));
                QStringList words;
                for (const QJsonValue &w : grid.value("words").toArray())
                    words << w.toString();
                QCOMPARE(words.size(), 16);
                QCOMPARE(QSet<QString>(words.begin(), words.end()).size(), 16);
                const QJsonArray groups = grid.value("groups").toArray();
                QCOMPARE(groups.size(), 4);
                QVector<QuatuorGroup> chosen;
                QSet<int> positions;
                for (int g = 0; g < 4; ++g) {
                    const QJsonObject o = groups.at(g).toObject();
                    QCOMPARE(o.value("level").toInt(), g + 1);
                    const auto found = std::find_if(bank.begin(), bank.end(), [&](const QuatuorGroup &b) {
                        return b.name == o.value("name").toString();
                    });
                    QVERIFY(found != bank.end());
                    chosen << *found;
                    const QJsonArray members = o.value("words").toArray();
                    QCOMPARE(members.size(), 4);
                    for (const QJsonValue &p : members) {
                        positions.insert(p.toInt());
                        QVERIFY(found->words.contains(words.value(p.toInt()))); // un mot montrable de son groupe
                    }
                }
                QCOMPARE(positions.size(), 16);
                QCOMPARE(quatuorSolutions(chosen, words), 1);
                for (int w = 0; w < 16; ++w) {
                    int fitting = 0;
                    for (const QuatuorGroup &g : chosen)
                        fitting += quatuorFits(g, words.at(w));
                    traps += fitting > 1;
                }
            }
        }
        QVERIFY(traps >= 20); // des pièges, souvent
        QCOMPARE(digest(grids.join('\n')), QString("47bb573d646d8d77"));

        ScriptRules js(package, "conversation");
        const QDate day(2026, 12, 2);
        const QJsonArray groups = js.dayData(day).toObject().value("groups").toArray();
        auto members = [&](int g) {
            QList<int> out;
            for (const QJsonValue &p : groups.at(g).toObject().value("words").toArray())
                out << p.toInt();
            return out;
        };
        auto guess = [](QList<int> words) {
            std::sort(words.begin(), words.end());
            QStringList out;
            for (int w : words)
                out << QString::number(w);
            return out.join('.');
        };
        const QString g0 = guess(members(0)), g1 = guess(members(1)), g2 = guess(members(2)), g3 = guess(members(3));
        auto miss = [&](int a, int b, int k) { // trois mots du groupe a, le k-ième du groupe b
            return guess(members(a).mid(0, 3) << members(b).at(k));
        };
        QList<int> reversed = members(0);
        std::sort(reversed.begin(), reversed.end(), std::greater<int>());
        QStringList unsorted;
        for (int w : reversed)
            unsorted << QString::number(w);
        QStringList payloads;
        for (const QString &ms : {QString("61000"), QString(" 61000"), QString("+61000"), QString("-5"), QString()})
            for (const QStringList &guesses :
                 {QStringList{g0, g1, g2, g3}, QStringList{miss(0, 1, 0), g3, g2, g1, g0},
                  QStringList{miss(0, 1, 0), miss(0, 1, 1), miss(0, 1, 2), miss(0, 1, 3)},
                  QStringList{g0, g1, miss(2, 3, 0), miss(2, 3, 1), miss(2, 3, 2), miss(2, 3, 3)},
                  QStringList{g0, g1}, QStringList{miss(0, 1, 0), miss(0, 1, 0), g0, g1, g2, g3},
                  QStringList{g0, g1, g2, g3, miss(0, 1, 0)}, QStringList{g0, miss(0, 1, 0), g1, g2, g3},
                  QStringList{unsorted.join('.'), g1, g2, g3}, QStringList{"0.1.2", g1, g2, g3},
                  QStringList{"0.1.2.16", g1, g2, g3}, QStringList{}})
                payloads << ms + ';' + guesses.join(',');
        payloads << "" << g0 + ',' + g1 + ',' + g2 + ',' + g3 << "61000;" + g0 + ',' + g1 + ',' + g2 + ',' + g3 + ";1";
        QCOMPARE(verdicts(js, day, payloads), QString("8 57f6f679e4ff0f8c"));
    }

    // L'interface du paquet Quatuor : choisir quatre mots, valider (à un mot près, déjà proposé, trouvé), mélanger, partie
    // gardée et reprise, gagnée ou perdue, puis figée ; la scène montre les groupes trouvés et les mots restants
    void quatuorPackageInterface()
    {
        const Package package = *Package::builtIn("quatuor");
        Script s;
        QVERIFY(s.load(package.source));
        s.setContext({{"seed", "conversation"}, {"lang", "fr"}}, package.assets);
        const QJsonObject data = ScriptRules(package, "conversation").dayData(QDate(2026, 12, 9)).toObject();
        const QJsonArray groups = data.value("groups").toArray();
        auto members = [&](int g) {
            QList<int> out;
            for (const QJsonValue &p : groups.at(g).toObject().value("words").toArray())
                out << p.toInt();
            return out;
        };
        auto guess = [](QList<int> words) {
            std::sort(words.begin(), words.end());
            QStringList out;
            for (int w : words)
                out << QString::number(w);
            return out.join('.');
        };
        QJsonObject view = s.call("start", {data, ""})->toObject();
        bool done = false;
        QString hint, saved = "-";
        auto send = [&](const QJsonObject &event) {
            const QJsonObject r = s.call("input", {data, view, event})->toObject();
            view = r.value("view").toObject();
            done = r.value("done").toBool();
            hint = r.value("hint").toString();
            if (r.contains("save"))
                saved = r.value("save").toString();
        };
        auto pick = [&](const QList<int> &words) {
            for (int w : words)
                send({{"click", QString("word:%1").arg(w)}});
        };
        auto buttons = [&] {
            QStringList out;
            for (const QJsonValue &b : s.call("buttons", {data, view})->toArray())
                out << b.toObject().value("label").toString() + (b.toObject().value("enabled").toBool() ? "+" : "-");
            return out.join(' ');
        };
        auto ids = [&] {
            int n = 0;
            for (const QJsonValue &item : s.call("render", {data, view})->toObject().value("items").toArray())
                n += item.toObject().contains("id");
            return n;
        };
        auto sel = [&] { return view.value("sel").toArray().size(); };
        const QString name0 = groups.at(0).toObject().value("name").toString();

        QCOMPARE(buttons(), QString("Valider- Mélanger+ Désélectionner-"));
        QCOMPARE(ids(), 16);
        const QList<int> near = members(0).mid(0, 3) << members(1).at(0);
        pick(near);
        pick({members(1).at(1)}); // déjà quatre : ignoré
        QCOMPARE(sel(), 4);
        QCOMPARE(buttons(), QString("Valider+ Mélanger+ Désélectionner+"));
        pick({members(0).at(0)}); // un mot choisi, choisi à nouveau : lâché
        QCOMPARE(sel(), 3);
        pick({members(0).at(0)});
        send({{"action", "submit"}});
        QCOMPARE(hint, QString("À un mot près… Plus que 3 erreurs permises."));
        QCOMPARE(saved, guess(near));
        QCOMPARE(sel(), 4); // le choix reste, à corriger
        send({{"key", "Enter"}});
        QCOMPARE(hint, QString("Déjà proposé."));
        QCOMPARE(view.value("guesses").toArray().size(), 1);
        send({{"key", "Escape"}});
        QCOMPARE(sel(), 0);
        send({{"click", "word:99"}});
        send({{"action", "submit"}}); // rien de choisi : rien
        QCOMPARE(sel(), 0);
        QCOMPARE(view.value("guesses").toArray().size(), 1);
        const QJsonArray before = view.value("order").toArray();
        send({{"action", "shuffle"}});
        QJsonArray after = view.value("order").toArray();
        QCOMPARE(after.size(), 16);
        QVERIFY(after != before);
        QSet<int> sorted;
        for (const QJsonValue &w : after)
            sorted.insert(w.toInt());
        QCOMPARE(sorted.size(), 16);

        pick(members(0));
        send({{"action", "submit"}});
        QCOMPARE(hint, QString("Bien vu : %1.").arg(name0));
        QCOMPARE(view.value("order").toArray().size(), 12);
        QCOMPARE(ids(), 12);
        pick(members(1));
        send({{"key", "Enter"}});
        pick(members(2));
        send({{"action", "submit"}});
        QVERIFY(!done);
        const QString partial = saved;

        // Partie gardée, reprise : les groupes trouvés restent rangés
        QJsonObject resumed = s.call("start", {data, partial})->toObject();
        QCOMPARE(resumed.value("order").toArray().size(), 4);
        QCOMPARE(resumed.value("guesses").toArray().size(), 4);
        QCOMPARE(s.call("start", {data, "1.2.3"})->toObject().value("order").toArray().size(), 16);

        pick(members(3));
        send({{"action", "submit"}});
        QVERIFY(done);
        QVERIFY(hint.isEmpty()); // la fenêtre ne publie pas une fin qui porte un hint (cf. ScriptDailyDialog::input)
        QCOMPARE(s.call("ended", {data, view})->toString(), QString("Les quatre groupes, 1 erreur !"));
        QCOMPARE(saved, QString());
        QVERIFY(view.value("readOnly").toBool());
        QCOMPARE(ids(), 0);
        pick(members(0)); // finie : plus rien ne bouge
        QCOMPARE(sel(), 0);
        QCOMPARE(buttons(), QString("Valider- Mélanger- Désélectionner-"));

        const QString payload = s.call("result", {data, view, 4200})->toString();
        QCOMPARE(payload, QString("4200;%1,%2,%3,%4,%5").arg(guess(near), guess(members(0)), guess(members(1)),
                                                            guess(members(2)), guess(members(3))));
        QJsonObject score = s.call("check", {data, payload})->toObject();
        QVERIFY(score.value("solved").toBool());
        QCOMPARE(score.value("rank").toInt(), 1);
        view = s.call("played", {data, payload})->toObject();
        QVERIFY(view.value("readOnly").toBool());
        QCOMPARE(view.value("order").toArray().size(), 0);
        // Une partie finie n'est pas reprise
        QCOMPARE(s.call("start", {data, payload.mid(5)})->toObject().value("guesses").toArray().size(), 0);

        // Perdue : quatre erreurs ; les groupes sont montrés
        view = s.call("start", {data, ""})->toObject();
        for (int k = 0; k < 4; ++k) {
            pick(members(0).mid(0, 3) << members(1).at(k));
            send({{"action", "submit"}});
            if (k < 3)
                send({{"key", "Escape"}});
        }
        QVERIFY(done);
        QVERIFY(hint.isEmpty());
        QCOMPARE(s.call("ended", {data, view})->toString(), QString("Perdu : voici les groupes."));
        QVERIFY(view.value("readOnly").toBool());
        score = s.call("check", {data, s.call("result", {data, view, 9000})->toString()})->toObject();
        QVERIFY(!score.value("solved").toBool());
        QCOMPARE(score.value("rank").toInt(), 7);
        int bands = 0;
        for (const QJsonValue &item : s.call("render", {data, view})->toObject().value("items").toArray())
            bands += item.toObject().value("rect").toArray().size() == 4 && !item.toObject().contains("id");
        QCOMPARE(bands, 4);

        // Scores et annonces
        auto call = [&](const char *f, const QJsonObject &score) { return s.call(f, {score})->toString(); };
        QCOMPARE(call("score", {{"solved", true}, {"rank", 0}, {"time", "1:42"}}), QString("sans faute · 1:42"));
        QCOMPARE(call("score", {{"solved", true}, {"rank", 2}, {"time", "1:42"}}), QString("2 erreurs · 1:42"));
        QCOMPARE(call("score", {{"solved", false}, {"rank", 5}, {"time", "3:10"}}), QString("2/4 · 3:10"));
        QCOMPARE(call("announce", {{"solved", true}, {"rank", 1}, {"time", "1:42"}, {"me", false}, {"name", "Alice"}}),
                 QString("🎻 Alice a trouvé les quatre groupes du Quatuor du jour en 1:42, avec 1 erreur."));
        QCOMPARE(call("announce", {{"solved", true}, {"rank", 0}, {"time", "1:42"}, {"me", true}, {"name", "Moi"}}),
                 QString("🎻 Vous avez trouvé les quatre groupes du Quatuor du jour en 1:42, sans erreur."));
        QCOMPARE(call("announce", {{"solved", false}, {"rank", 6}, {"time", "2:00"}, {"me", false}, {"name", "Bob"}}),
                 QString("🎻 Bob n'a trouvé qu'un groupe sur 4 au Quatuor du jour."));
        QCOMPARE(call("announce", {{"solved", false}, {"rank", 7}, {"time", "2:00"}, {"me", true}, {"name", "Moi"}}),
                 QString("🎻 Vous n'avez trouvé aucun groupe du Quatuor du jour."));

        // En anglais, les messages suivent
        s.setContext({{"seed", "conversation"}, {"lang", "en"}}, package.assets);
        view = s.call("start", {data, ""})->toObject();
        QCOMPARE(buttons(), QString("Submit- Shuffle+ Deselect-"));
        pick(near);
        send({{"action", "submit"}});
        QCOMPARE(hint, QString("One away… 3 mistakes left."));
    }

    // Le paquet du go reconstitue les mêmes parties et les mêmes tournois que le C++, sur des centaines de journaux
    // tirés au hasard (défis, coups légaux ou non, embranchements, décomptes, délais, tournois, enregistrements forgés)
    // Les journaux de go figés (tests/tst_script/go-logs.bin, qCompress d'un JSON) : 300 journaux tirés au hasard
    // (défis, coups légaux ou non, embranchements, décomptes, délais, tournois, enregistrements forgés) et deux longues
    // parties (9×9, 120 coups ; 19×19, 300 coups), écrits par l'ancien générateur C++, qui jouait les coups légaux
    static QJsonObject goLogs()
    {
        QFile f(QFINDTESTDATA("go-logs.bin"));
        if (!f.open(QIODevice::ReadOnly))
            return {};
        return QJsonDocument::fromJson(qUncompress(f.readAll())).object();
    }

    // Le paquet du go reconstitue les parties et les tournois de ces journaux comme le faisait le C++ des premières
    // versions (comparé alors partie par partie, champ par champ) : figé
    void goPackageRebuild()
    {
        const Package package = *Package::builtIn("go");
        QCOMPARE(package.kind, QString("match"));
        Script s;
        QVERIFY2(s.load(package.source), qPrintable(s.error()));
        s.setContext({}, package.assets);
        const QJsonArray logs = goLogs().value("random").toArray();
        QCOMPARE(logs.size(), 300);
        int matches = 0, finished = 0, counted = 0, tournaments = 0, branched = 0;
        QStringList rebuilt;
        for (const QJsonValue &log : logs) {
            const std::optional<QJsonValue> r = s.call("rebuild", QJsonArray{log}, 10000);
            QVERIFY2(r, qPrintable(s.error()));
            QJsonArray out;
            for (const QJsonValue &m : r->toObject().value("matches").toArray()) {
                const QJsonObject n = scriptMatch(m.toObject());
                out << n;
                ++matches;
                finished += n.value("status") == "finished";
                counted += n.value("end") == "count";
            }
            for (const QJsonValue &t : r->toObject().value("tournaments").toArray()) {
                out << scriptTournament(t.toObject());
                ++tournaments;
            }
            rebuilt << QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
            const QJsonArray events = log.toArray();
            for (const QJsonValue &v : events) {
                const QJsonObject e = v.toObject();
                if (e.value("kind") != "move")
                    continue;
                int same = 0;
                for (const QJsonValue &o : events)
                    same += o.toObject().value("kind") == "move" && o.toObject().value("round") == e.value("round")
                            && o.toObject().value("payload").toString().section(';', 0, 1)
                                   == e.value("payload").toString().section(';', 0, 1);
                branched += same > 1;
            }
        }
        // Le hasard couvre bien les cas : parties finies, décomptes acceptés, embranchements, tournois
        qInfo() << "parties" << matches << "finies" << finished << "décomptes" << counted << "coups en concurrence"
                << branched << "tournois" << tournaments;
        QCOMPARE(QList<int>({matches, finished, counted, branched, tournaments}), QList<int>({792, 366, 56, 4616, 160}));
        QCOMPARE(digest(rebuilt.join('\n')), QString("3cf33f2e29a4acab"));
    }

    // Le temps passé dans chaque fonction du plateau du go, pour une partie : un moteur ordinaire (avec Date), hors du
    // bac à sable ; diagnostic seulement
    static QString goBoardProfile(const QString &source, const QJsonArray &events)
    {
        QJSEngine engine;
        engine.globalObject().setProperty("EVENTS", QString::fromUtf8(QJsonDocument(events).toJson()));
        // La seule empreinte demandée : celle de la manche du défi (cf. createdBy)
        const QString round = events.at(0).toObject().value("round").toString();
        const QString author = events.at(0).toObject().value("author").toString();
        const QByteArray hash = QCryptographicHash::hash(
            ("p2pchat-go-round" + QByteArray(1, '\0') + author.toUtf8() + QByteArray(1, '\0') + round.left(8).toUtf8()),
            QCryptographicHash::Sha256);
        engine.globalObject().setProperty("HASH", QString::fromLatin1(hash.toHex()));
        const QJSValue r = engine.evaluate("(function () {" + source + R"JS(
            ;const P = Game.prototype, stats = {};
            Object.keys(P).forEach(function (k) {
                const f = P[k];
                stats[k] = { n: 0, ms: 0 };
                P[k] = function () {
                    const t = Date.now();
                    try { return f.apply(this, arguments); } finally { stats[k].n++; stats[k].ms += Date.now() - t; }
                };
            });
            const ctx = { me: "A", now: 0, names: {}, lang: "fr", otherVersions: 0, hash: function () { return HASH; } };
            const t = Date.now();
            app.rebuild(JSON.parse(EVENTS), ctx);
            return "total " + (Date.now() - t) + " ms ; " + Object.keys(stats).filter(function (k) { return stats[k].n; })
                .map(function (k) { return k + " " + stats[k].n + "× " + stats[k].ms + " ms"; }).join(", ");
        })())JS");
        return r.toString();
    }

    // Les cas lourds restent rapides : une rafale de réclamations au temps, et une partie très longue sur 19×19
    void goPackageStaysFast()
    {
        const Package package = *Package::builtIn("go");
        Script s;
        QVERIFY(s.load(package.source));
        const QString round = Apps::roundId("a-device", "00000001");
        auto rebuildMs = [&s](const QJsonArray &events, int *matches) {
            QElapsedTimer timer;
            timer.start();
            const std::optional<QJsonValue> r = s.call("rebuild", QJsonArray{QJsonValue(events)}, 30000);
            *matches = r ? int(r->toObject().value("matches").toArray().size()) : -1;
            return timer.elapsed();
        };
        const QJsonObject logs = goLogs();
        QJsonArray flood = logs.value("game9").toArray();
        QCOMPARE(flood.size(), 2 + 120);
        for (int i = 0; i < 20000; ++i)
            flood << eventJson({QString("t%1").arg(i), round, "timeout", QString("m%1").arg(1 + i % 120, 4, 10, QChar('0')),
                                i % 2 ? "a-device" : "b-device", i % 2 ? "A" : "B", 200000});
        int matches = 0;
        const qint64 floodMs = rebuildMs(flood, &matches);
        QCOMPARE(matches, 1);
        const QJsonArray longGame = logs.value("game19").toArray();
        QCOMPARE(longGame.size(), 2 + 300);
        const qint64 longMs = rebuildMs(longGame, &matches);
        QCOMPARE(matches, 1);
        qInfo() << "rafale" << floodMs << "ms ; partie de 300 coups en 19x19 :" << longMs << "ms";
        if (longMs > 1000 || qEnvironmentVariableIsSet("P2PCHAT_PROFILE")) // lent sur cette plateforme : où part le temps, dans le journal (la CI de macOS)
            qInfo().noquote() << "profil :" << goBoardProfile(package.source, longGame);
        QVERIFY2(floodMs < 3000, qPrintable(QString::number(floodMs)));
        QVERIFY2(longMs < 3000, qPrintable(QString::number(longMs)));
    }

    // Ce que l'application demande au paquet du go : des actions vérifiées et écrites (refusées si elles ne sont pas
    // permises), des annonces rédigées, en français ou en anglais, sans qu'un nom piégé décale la phrase
    void goPackageActsAndAnnounces()
    {
        const Package package = *Package::builtIn("go");
        Script s;
        QVERIFY(s.load(package.source));
        const QString round = Apps::roundId("a-device", "00000001");
        QList<Apps::Event> log{
            {"c", round, QStringLiteral("challenge"), goChallenge(9, false, "B"), "a-device", "A", 1000},
            {"ok", round, QStringLiteral("accept"), "", "b-device", "B", 2000}};
        auto rebuild = [&] {
            QJsonArray events;
            for (const Apps::Event &e : log)
                events << eventJson(e);
            return s.call("rebuild", QJsonArray{QJsonValue(events)})->toObject();
        };
        auto act = [&](const QString &me, const QJsonObject &request) {
            s.setContext({{"me", me}, {"now", 1000.0 * 3600 * 24 * 30}, {"lang", "fr"}});
            return s.call("action", {rebuild(), request})->toObject();
        };
        // Défi : pas à soi-même, une taille et un délai permis ; la manche vient de l'application
        QVERIFY(act("A", {{"type", "challenge"}, {"round", "r"}, {"opponent", "A"}, {"size", 9}, {"moveDays", 3}}).isEmpty());
        QVERIFY(act("A", {{"type", "challenge"}, {"round", "r"}, {"opponent", "B"}, {"size", 10}, {"moveDays", 3}}).isEmpty());
        QVERIFY(act("A", {{"type", "challenge"}, {"opponent", "B"}, {"size", 9}, {"moveDays", 3}}).isEmpty());
        const QJsonObject challenge =
            act("A", {{"type", "challenge"}, {"round", "r"}, {"opponent", "B"}, {"size", 13}, {"color", "white"}, {"moveDays", 7}});
        QCOMPARE(challenge.value("payload").toString(), goChallenge(13, true, "B", 7));
        // Jouer : à son tour, un coup permis, écrit comme le C++
        QVERIFY(act("B", {{"type", "play"}, {"id", round}, {"point", 40}}).isEmpty()); // les noirs commencent
        const QJsonObject move = act("A", {{"type", "play"}, {"id", round}, {"point", 40}});
        QCOMPARE(move.value("kind").toString(), QString("move"));
        QCOMPARE(move.value("payload").toString(), goMove(1, "", 9, 40));
        log << Apps::Event{"m1", round, "move", move.value("payload").toString(), "a-device", "A", 3000};
        QVERIFY(act("B", {{"type", "play"}, {"id", round}, {"point", 40}}).isEmpty()); // occupé
        QCOMPARE(act("B", {{"type", "play"}, {"id", round}, {"point", -1}}).value("payload").toString(), QString("2;m1;pass"));
        QVERIFY(act("C", {{"type", "resign"}, {"id", round}}).isEmpty()); // pas un joueur
        QCOMPARE(act("B", {{"type", "resign"}, {"id", round}}).value("payload").toString(), QString("m1"));
        // Au temps : le délai (3 jours) est passé depuis le coup de A, c'est à B : A réclame, pas B
        QCOMPARE(act("A", {{"type", "timeout"}, {"id", round}}).value("payload").toString(), QString("m1"));
        QVERIFY(act("B", {{"type", "timeout"}, {"id", round}}).isEmpty());
        // Tournoi : un nom, rogné
        QVERIFY(act("A", {{"type", "tournament"}, {"round", "t"}, {"name", "  "}, {"size", 9}, {"moveDays", 3}}).isEmpty());
        QCOMPARE(act("A", {{"type", "tournament"}, {"round", "t"}, {"name", " Noël "}, {"size", 9}, {"moveDays", 3}})
                     .value("payload").toString(),
                 QString("9;3;Noël"));

        // Annonces : les noms viennent de l'application ; « %2 » dans un nom reste tel quel
        auto announce = [&](const QString &me, const QString &lang, const Apps::Event &e) {
            s.setContext({{"me", me}, {"lang", lang}, {"names", QJsonObject{{"A", "Alice %2"}, {"B", "Bob"}}}});
            QStringList out;
            for (const QJsonValue &v : s.call("announce", {rebuild(), eventJson(e)})->toArray())
                out << v.toObject().value("text").toString();
            return out;
        };
        QCOMPARE(announce("C", "fr", log[0]), QStringList({"⚫ Alice %2 défie Bob au go (9×9)."}));
        QCOMPARE(announce("B", "en", log[0]), QStringList({"⚫ Alice %2 challenges you to a game of go (9×9)."}));
        QCOMPARE(announce("C", "fr", log[1]),
                 QStringList({"⚫ La partie de go commence : Alice %2 avec les noirs, Bob avec les blancs."}));
        QVERIFY(announce("C", "fr", log[2]).isEmpty()); // un coup : rien
        log << Apps::Event{"r", round, "resign", "m1", "b-device", "B", 4000};
        QCOMPARE(announce("A", "en", log.last()), QStringList({"⚫ Bob resigns the go game: you win."}));

        // En double (deux postes liés de Bob acceptent, reprennent…) : une seule annonce, la même pour tous
        log << Apps::Event{"ok2", round, "accept", "", "b2-device", "B", 2500};
        QVERIFY(announce("C", "fr", log.last()).isEmpty());
        QCOMPARE(announce("C", "fr", log[1]).size(), 1);
        const QString t = Apps::roundId("a-device", "00000009");
        log << Apps::Event{"t1", t, "tournament", "9;3;Noël", "a-device", "A", 5000}
            << Apps::Event{"t2", t, "tournament", "9;3;Noël", "a-device", "A", 5001}
            << Apps::Event{"x1", t, "cancel", "", "a-device", "A", 6000}
            << Apps::Event{"x2", t, "cancel", "", "a-device", "A", 6001};
        QCOMPARE(announce("C", "fr", log[log.size() - 4]).size(), 1);
        QVERIFY(announce("C", "fr", log[log.size() - 3]).isEmpty());
        QCOMPARE(announce("C", "fr", log[log.size() - 2]).size(), 1);
        QVERIFY(announce("C", "fr", log.last()).isEmpty());
    }

    // L'interface du paquet du go, comme l'ancien goban : clics et clavier (curseur bloqué aux bords) sur une partie,
    // marquage des groupes morts au décompte (tout le groupe, puis démarqué ; une intersection vide ne marque rien)
    void goPackageInterface()
    {
        const Package package = *Package::builtIn("go");
        Script s;
        QVERIFY(s.load(package.source));
        const QString round = Apps::roundId("a-device", "00000001");
        QList<Apps::Event> log{
            {"c", round, QStringLiteral("challenge"), goChallenge(9, false, "B"), "a-device", "A", 1000},
            {"ok", round, QStringLiteral("accept"), "", "b-device", "B", 2000}};
        auto state = [&] {
            QJsonArray events;
            for (const Apps::Event &e : log)
                events << eventJson(e);
            return s.call("rebuild", QJsonArray{QJsonValue(events)})->toObject();
        };
        auto setMe = [&s](const QString &me) {
            s.setContext({{"me", me}, {"now", 3000.0}, {"lang", "fr"}, {"names", QJsonObject{{"A", "vous"}, {"B", "Bob"}}},
                          {"members", QJsonArray{QJsonObject{{"player", "B"}, {"name", "Bob"}}}}});
        };
        setMe("A");
        QJsonObject view = s.call("start", {state()})->toObject();
        QJsonObject answer;
        auto send = [&](const QJsonObject &event) {
            answer = s.call("input", {state(), view, event})->toObject();
            view = answer.value("view").toObject();
        };
        auto act = [&] { return answer.value("act").toObject(); };
        send({{"changed", true}});
        QCOMPARE(view.value("current").toString(), "m:" + round);
        // À nous : un clic sur une intersection joue ; les flèches déplacent le curseur, bloqué au bord
        send({{"click", QString("pt:%1").arg(goPoint(9, "C3"))}});
        QCOMPARE(act().value("type").toString(), QString("play"));
        QCOMPARE(act().value("point").toInt(), goPoint(9, "C3"));
        for (int i = 0; i < 12; ++i)
            send({{"key", "ArrowUp"}});
        send({{"key", "ArrowLeft"}});
        QCOMPARE(view.value("cursor").toInt(), goPoint(9, "D9"));
        send({{"key", "Enter"}});
        QCOMPARE(act().value("point").toInt(), goPoint(9, "D9"));
        // Pas à nous : rien ne se joue
        setMe("B");
        send({{"click", QString("pt:%1").arg(goPoint(9, "C3"))}});
        QVERIFY(act().isEmpty());
        send({{"click", "pass"}}); // demandé, mais refusé par action : ce n'est pas notre tour
        QVERIFY(s.call("action", {state(), act()})->isNull());

        // Décompte : un clic marque tout le groupe, un second le démarque ; l'intersection vide, rien
        QString previous;
        int n = 0;
        for (const char *point : {"C3", "E5", "C4", "pass", "pass"}) {
            const QString id = QString("m%1").arg(++n);
            log << Apps::Event{id, round, QStringLiteral("move"), goMove(n, previous, 9, goPoint(9, point)),
                                n % 2 ? "a-device" : "b-device", n % 2 ? "A" : "B", 2000 + n * 1000LL};
            previous = id;
        }
        QCOMPARE(state().value("matches").toArray()[0].toObject().value("status").toString(), QString("counting"));
        setMe("A");
        send({{"changed", true}});
        auto marked = [&view] {
            QSet<int> out;
            for (const QJsonValue &p : view.value("marked").toObject().value("dead").toArray())
                out.insert(p.toInt());
            return out;
        };
        send({{"click", QString("pt:%1").arg(goPoint(9, "C4"))}});
        QCOMPARE(marked(), QSet<int>({goPoint(9, "C3"), goPoint(9, "C4")}));
        send({{"click", QString("pt:%1").arg(goPoint(9, "D4"))}});
        QCOMPARE(marked().size(), 2);
        send({{"click", QString("pt:%1").arg(goPoint(9, "C3"))}});
        QVERIFY(marked().isEmpty());
        send({{"click", "propose"}});
        QCOMPARE(act().value("type").toString(), QString("propose"));
        QCOMPARE(act().value("dead").toArray().size(), 0);
    }

    // ---- Démineur : n'existe qu'en paquet ; ses résultats sont vérifiés en rejouant la partie

    // Les mines d'une partie de débutant : les cases où un deuxième clic fait perdre (seul résultat valable possible)
    static QSet<int> minesOf(Script &s, const QString &round, int first)
    {
        QSet<int> out;
        for (int c = 0; c < 81; ++c) {
            const Apps::Event e{"x", round, "result", QString("beginner;1000;%1.%2").arg(first).arg(c), "a-device", "A", 1};
            const QJsonArray results =
                s.call("rebuild", QJsonArray{QJsonValue(QJsonArray{eventJson(e)})})->toObject().value("results").toArray();
            if (!results.isEmpty() && !results[0].toObject().value("won").toBool())
                out.insert(c);
        }
        return out;
    }

    void minesPackage()
    {
        const Package package = *Package::builtIn("mines");
        QCOMPARE(package.kind, QString("free"));
        QVERIFY(Package::builtInIds().contains("mines"));
        Script s;
        QVERIFY2(s.load(package.source), qPrintable(s.error()));
        const QString round = Apps::roundId("a-device", "00000001");

        // Mines posées au premier clic : jamais sur la case ni ses voisines ; toujours les mêmes pour cette manche
        // (une autre grille rendrait faux les résultats déjà publiés)
        const QSet<int> mines = minesOf(s, round, 40);
        QCOMPARE(mines.size(), 10);
        for (int c : {30, 31, 32, 39, 40, 41, 48, 49, 50})
            QVERIFY(!mines.contains(c));
        QList<int> sorted(mines.cbegin(), mines.cend());
        std::sort(sorted.begin(), sorted.end());
        QCOMPARE(sorted, QList<int>({6, 22, 23, 28, 45, 56, 58, 59, 62, 75}));
        QVERIFY(minesOf(s, Apps::roundId("a-device", "00000002"), 40) != mines);

        // Une partie gagnée, jouée par l'interface : chaque case sans mine, puis le résultat à publier
        QJsonObject state = s.call("rebuild", QJsonArray{QJsonValue(QJsonArray())})->toObject();
        auto setContext = [&](qint64 now, const QString &progress = {}) {
            s.setContext({{"me", "A"}, {"now", double(now)}, {"lang", "fr"}, {"round", round}, {"progress", progress},
                          {"names", QJsonObject{{"A", "vous"}, {"B", "Bob"}}}});
        };
        setContext(1000);
        QJsonObject view = s.call("start", {state})->toObject();
        QJsonObject answer;
        auto send = [&](const QJsonObject &event) {
            answer = s.call("input", {state, view, event})->toObject();
            view = answer.value("view").toObject();
        };
        send({{"flag", "c:0"}}); // pas de drapeau avant le premier clic
        QCOMPARE(view.value("games").toObject().value("beginner").toObject().value("flags").toArray().size(), 0);
        send({{"click", "c:40"}});
        const int someMine = sorted.first();
        send({{"flag", QString("c:%1").arg(someMine)}});
        send({{"click", QString("c:%1").arg(someMine)}}); // sous un drapeau : rien
        QVERIFY(!answer.contains("act"));
        // Gardée sur ce poste : rouverte telle quelle
        const QString saved = answer.value("save").toString();
        setContext(2000, saved);
        QCOMPARE(s.call("start", {state})->toObject().value("games"), view.value("games"));
        QJsonObject request;
        for (int c = 0; c < 81 && request.isEmpty(); ++c) {
            if (mines.contains(c))
                continue;
            setContext(4000 + c);
            send({{"click", QString("c:%1").arg(c)}});
            request = answer.value("act").toObject();
        }
        QCOMPARE(request.value("type").toString(), QString("result"));
        QCOMPARE(request.value("round").toString(), round);
        QCOMPARE(request.value("ms").toDouble(), double(4000 + request.value("moves").toArray().last().toInt() - 1000));
        const QJsonObject record = s.call("action", {state, request})->toObject();
        QCOMPARE(record.value("kind").toString(), QString("result"));
        QVERIFY(record.value("payload").toString().startsWith("beginner;"));
        QVERIFY(s.call("action", {state, QJsonObject{{"type", "result"}, {"level", "beginner"}, {"round", round},
                                                      {"moves", QJsonArray{40}}, {"ms", 5}}})->isNull()); // pas finie

        // Valable une fois, publié par le poste qui a créé la manche ; ni coup après la fin, ni nombre mal écrit
        const QString won = record.value("payload").toString();
        QList<Apps::Event> log{
            {"w", round, "result", won, "a-device", "A", 10},
            {"again", round, "result", won, "a-device", "A", 11},
            {"other", round, "result", won, "b-device", "B", 12},
            {"more", Apps::roundId("a-device", "00000003"), "result", won + QString(".%1").arg(someMine), "a-device", "A", 13},
            {"zero", Apps::roundId("a-device", "00000004"), "result", "beginner;01;40", "a-device", "A", 14},
            {"bad", Apps::roundId("a-device", "00000005"), "result", "huge;10;40", "a-device", "A", 15},
        };
        QJsonArray events;
        for (const Apps::Event &e : log)
            events << eventJson(e);
        state = s.call("rebuild", QJsonArray{QJsonValue(events)})->toObject();
        const QJsonArray results = state.value("results").toArray();
        QCOMPARE(results.size(), 1);
        QCOMPARE(results[0].toObject().value("id").toString(), QString("w"));
        QVERIFY(results[0].toObject().value("won").toBool());
        QVERIFY(s.call("action", {state, request})->isNull()); // déjà publié
        // Le même chez tous, quel que soit l'ordre d'arrivée : le plus ancien de la manche (« w », publié à 10)
        QJsonArray reversed;
        for (auto it = log.crbegin(); it != log.crend(); ++it)
            reversed << eventJson(*it);
        const QJsonArray again = s.call("rebuild", QJsonArray{QJsonValue(reversed)})->toObject().value("results").toArray();
        QCOMPARE(again.size(), 1);
        QCOMPARE(again[0].toObject().value("id").toString(), QString("w"));
        // Chrono nul : ni publié, ni compté
        const QString other = Apps::roundId("a-device", "00000006");
        const Apps::Event zero{"z", other, "result", "beginner;0;" + won.section(';', 2), "a-device", "A", 16};
        QVERIFY(s.call("rebuild", QJsonArray{QJsonValue(QJsonArray{eventJson(zero)})})->toObject()
                    .value("results").toArray().isEmpty());
        QJsonObject instant = request;
        instant.insert("ms", 0);
        const QJsonObject empty = s.call("rebuild", QJsonArray{QJsonValue(QJsonArray())})->toObject();
        QVERIFY(s.call("action", {empty, instant})->isNull());
        QVERIFY(s.call("action", {empty, request})->isObject());

        // Annoncée (les parties perdues ne le sont pas), classée
        s.setContext({{"me", "B"}, {"lang", "fr"}, {"names", QJsonObject{{"A", "Alice"}}}});
        const QJsonArray lines = s.call("announce", {state, eventJson(log[0])})->toArray();
        QCOMPARE(lines.size(), 1);
        QVERIFY2(lines[0].toObject().value("text").toString().startsWith("💣 Alice a déminé une grille débutant en "),
                 qPrintable(lines[0].toObject().value("text").toString()));
        QVERIFY(lines[0].toObject().value("text").toString().endsWith("record de la conversation !"));
        setContext(9000);
        send({{"select", "rank:beginner"}});
        const QJsonObject page = s.call("page", {state, view})->toObject();
        const QJsonArray rows = page.value("main").toArray()[1].toObject().value("table").toObject().value("rows").toArray();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows[0].toArray()[1].toString(), QString("vous"));
    }

    // ---- Cocoban : n'existe qu'en paquet ; ses résultats sont vérifiés en rejouant les coups

    void cocobanPackage()
    {
        const Package package = *Package::builtIn("cocoban");
        QCOMPARE(package.kind, QString("free"));
        // Les niveaux ne doivent jamais changer : les résultats publiés en dépendent
        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(package.assets.value("levels.txt"), QCryptographicHash::Sha256)
                                         .toHex().left(16)),
                 QString("dbf824ec197762a1"));
        Script s;
        QVERIFY2(s.load(package.source), qPrintable(s.error()));
        const QString round = Apps::roundId("a-device", "00000001");
        auto setContext = [&](qint64 now, const QString &progress = {}) {
            s.setContext({{"me", "A"}, {"now", double(now)}, {"lang", "fr"}, {"round", round}, {"progress", progress},
                          {"names", QJsonObject{{"A", "vous"}}}},
                         package.assets);
        };
        setContext(1000);
        auto rebuild = [&](const QList<Apps::Event> &log) {
            QJsonArray events;
            for (const Apps::Event &e : log)
                events << eventJson(e);
            return s.call("rebuild", QJsonArray{QJsonValue(events)})->toObject();
        };
        QJsonObject state = rebuild({});

        // Niveau 1, joué par l'interface : un clic pour marcher, une caisse voisine cliquée, les flèches, une annulation
        QJsonObject view = s.call("start", {state})->toObject(), answer;
        QCOMPARE(view.value("current").toInt(), 1);
        auto send = [&](const QJsonObject &event) {
            answer = s.call("input", {state, view, event})->toObject();
            view = answer.value("view").toObject();
        };
        auto moves = [&] { return view.value("games").toObject().value("1").toObject().value("moves").toString(); };
        const QJsonArray pages = s.call("page", {state, view})->toObject().value("sidebar").toObject().value("items").toArray();
        QCOMPARE(pages.size(), 33);
        // Un clic loin du joueur : il y marche, un pas maintenant puis un par {tick}, la partie gardée à l'arrivée
        send({{"click", "c:25"}});        // (1, 3) : deux pas vers le bas
        QCOMPARE(moves(), QString("d"));
        QCOMPARE(view.value("walking").toString(), QString("d"));
        QVERIFY(!answer.contains("save"));
        QCOMPARE(s.call("page", {state, view})->toObject().value("tick").toInt(), 70);
        send({{"tick", true}});
        QCOMPARE(moves(), QString("dd"));
        QCOMPARE(view.value("walking").toString(), QString());
        QVERIFY(answer.contains("save"));
        QCOMPARE(s.call("page", {state, view})->toObject().value("tick").toInt(), 1000); // le chrono, seulement
        // Un enregistrement arrivé ne l'arrête pas ; un autre clic, si (le joueur part de là où il est)
        send({{"click", "restart"}});
        send({{"click", "c:26"}});        // (2, 3) : trois pas
        QCOMPARE(view.value("walking").toString().size(), 2);
        send({{"changed", true}});
        QCOMPARE(view.value("walking").toString().size(), 2);
        send({{"click", "c:9"}});         // retour au départ : un pas
        QCOMPARE(moves().size(), 2);
        QCOMPARE(view.value("walking").toString(), QString());
        send({{"tick", true}});
        QCOMPARE(moves().size(), 2);
        send({{"click", "restart"}});
        QCOMPARE(moves(), QString());
        send({{"click", "c:10"}});        // (2, 1) : un pas à droite
        QCOMPARE(moves(), QString("r"));
        send({{"click", "c:11"}});        // la caisse voisine : poussée
        QCOMPARE(moves(), QString("rR"));
        send({{"key", "ArrowDown"}});
        send({{"key", "Backspace"}});
        QCOMPARE(moves(), QString("rR"));
        send({{"click", "c:1"}});         // un mur : rien
        QCOMPARE(moves(), QString("rR"));
        QJsonObject request;
        for (const char *key : {"ArrowRight", "ArrowRight", "ArrowDown", "ArrowLeft", "ArrowLeft", "ArrowLeft",
                                "ArrowDown", "ArrowRight", "ArrowRight"}) {
            setContext(5000);
            send({{"key", key}});
        }
        QVERIFY(!answer.contains("act"));
        // Gardée sur ce poste : rouverte telle quelle
        setContext(6000, answer.value("save").toString());
        QCOMPARE(s.call("start", {state})->toObject().value("games"), view.value("games"));
        send({{"key", "ArrowRight"}});
        request = answer.value("act").toObject();
        QCOMPARE(request.value("moves").toString(), QString("rRRRdllldRRR"));
        QCOMPARE(request.value("ms").toDouble(), 5000.0); // du premier pas (1000) à la fin (6000)
        const QJsonObject record = s.call("action", {state, request})->toObject();
        QCOMPARE(record.value("payload").toString(), QString("1;5000;r3Rd3ld3R"));

        // Valable une fois, du poste qui a créé la manche ; coups impossibles, mal notés ou pas résolus refusés
        auto other = [](const char *nonce) { return Apps::roundId("a-device", nonce); };
        const QList<Apps::Event> log{
            {"w", round, "result", "1;5000;r3Rd3ld3R", "a-device", "A", 10},
            {"again", round, "result", "1;4000;r3Rd3ld3R", "a-device", "A", 11},
            {"thief", round, "result", "1;3000;r3Rd3ld3R", "b-device", "B", 12},
            {"lower", other("00000002"), "result", "1;10;rrRRdllldRRR", "a-device", "A", 13},
            {"short", other("00000003"), "result", "1;10;r3R", "a-device", "A", 14},
            {"wall", other("00000004"), "result", "1;10;u", "a-device", "A", 15},
            {"zero", other("00000005"), "result", "1;10;0r", "a-device", "A", 16},
            {"level", other("00000006"), "result", "34;10;r3Rd3ld3R", "a-device", "A", 17},
            {"slower", other("00000007"), "result", "1;9000;rRRRdllldRRRlr", "a-device", "A", 18},
        };
        state = rebuild(log);
        const QJsonArray results = state.value("results").toArray();
        QCOMPARE(results.size(), 2);
        QCOMPARE(results[0].toObject().value("id").toString(), QString("w"));
        QCOMPARE(results[0].toObject().value("pushes").toInt(), 6);
        QCOMPARE(results[0].toObject().value("moves").toInt(), 12);
        QCOMPARE(results[1].toObject().value("id").toString(), QString("slower"));
        QVERIFY(s.call("action", {state, request})->isNull()); // déjà publié
        // Le même chez tous, quel que soit l'ordre d'arrivée : le plus ancien de la manche (« w », publié à 10)
        const QList<Apps::Event> reversed(log.crbegin(), log.crend());
        QStringList ids;
        for (const QJsonValue &r : rebuild(reversed).value("results").toArray())
            ids << r.toObject().value("id").toString();
        QCOMPARE(ids, QStringList({"slower", "w"})); // dans l'ordre d'arrivée
        // Chrono nul : ni publié, ni compté
        QVERIFY(rebuild({{"z", other("00000008"), "result", "1;0;r3Rd3ld3R", "a-device", "A", 19}})
                    .value("results").toArray().isEmpty());
        QJsonObject instant = request;
        instant.insert("ms", 0);
        QVERIFY(s.call("action", {rebuild({}), instant})->isNull());
        QVERIFY(s.call("action", {rebuild({}), request})->isObject());

        // Annoncé ; classé : la meilleure partie de chaque joueur, le moins de poussées puis de coups
        s.setContext({{"me", "B"}, {"lang", "fr"}, {"names", QJsonObject{{"A", "Alice"}}}}, package.assets);
        QCOMPARE(s.call("announce", {state, eventJson(log[0])})->toArray()[0].toObject().value("text").toString(),
                 QString("📦 Alice a résolu le niveau 1 de Cocoban en 6 poussées et 12 coups : record de la conversation !"));
        QCOMPARE(s.call("announce", {state, eventJson(log[8])})->toArray()[0].toObject().value("text").toString(),
                 QString("📦 Alice a résolu le niveau 1 de Cocoban en 6 poussées et 14 coups"));
        setContext(9000);
        send({{"click", "ranking"}});
        const QJsonArray rows = s.call("page", {state, view})->toObject().value("main").toArray()[1].toObject()
                                    .value("table").toObject().value("rows").toArray();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows[0].toArray()[2].toString(), QString("6"));
        QCOMPARE(rows[0].toArray()[3].toString(), QString("12"));
        QCOMPARE(rows[0].toArray()[5].toString(), QString("2"));
    }

    // ---- Fichiers .p2papp : un paquet signé par son auteur, vérifié avant d'être chargé

    void packageArchive()
    {
        const QByteArray seed = Ed25519::generateSeed();
        QMap<QString, QByteArray> files = Package::filesOf(":/apps/cocoban");
        QCOMPARE(QStringList(files.keys()),
                 QStringList({"app.js", "assets/levels.txt", "assets/sprites.png", "manifest.json"}));
        QString error;
        const QByteArray archive = Package::pack(files, seed, &error);
        QVERIFY2(!archive.isEmpty(), qPrintable(error));
        const std::optional<Package> p = Package::fromArchive(archive, &error);
        QVERIFY2(p, qPrintable(error));
        QCOMPARE(p->id, QString("cocoban"));
        QCOMPARE(p->author, Ed25519::publicKey(seed));
        QCOMPARE(p->fingerprint, Package::fingerprintOf(files));
        QCOMPARE(p->fingerprint.size(), 64);
        QCOMPARE(p->assets.value("sprites.png"), files.value("assets/sprites.png"));
        QCOMPARE(p->source, Package::builtIn("cocoban")->source);
        QVERIFY(Package::builtIn("cocoban")->fingerprint.isEmpty()); // intégré : pas d'empreinte

        // L'empreinte ne dépend que du contenu : un autre auteur, une autre mise en forme, même empreinte
        QJsonObject o = QJsonDocument::fromJson(archive).object();
        const QByteArray other = Package::pack(files, Ed25519::generateSeed());
        QCOMPARE(Package::fromArchive(other)->fingerprint, p->fingerprint);
        QCOMPARE(Package::fromArchive(QJsonDocument(o).toJson(QJsonDocument::Compact))->fingerprint, p->fingerprint);

        // Modifié après la signature, signé par un autre, ou mal formé : refusé
        auto altered = [&](const std::function<void(QJsonObject &)> &change) {
            QJsonObject copy = o;
            change(copy);
            QString why;
            return Package::fromArchive(QJsonDocument(copy).toJson(), &why) ? QString() : why;
        };
        auto setFile = [](QJsonObject &a, const QString &path, const QByteArray &content) {
            QJsonObject f = a.value("files").toObject();
            f.insert(path, QString::fromLatin1(content.toBase64()));
            a.insert("files", f);
        };
        QVERIFY(altered([&](QJsonObject &a) { setFile(a, "app.js", "const app = {};"); }).contains("signature"));
        QVERIFY(altered([&](QJsonObject &a) { setFile(a, "assets/extra.txt", "x"); }).contains("signature"));
        QVERIFY(altered([&](QJsonObject &a) {
                    a.insert("author", QString::fromLatin1(Ed25519::publicKey(Ed25519::generateSeed()).toBase64()));
                }).contains("signature"));
        QVERIFY(altered([](QJsonObject &a) { a.insert("signature", "pas du base64 !"); }).contains("signature"));
        QVERIFY(altered([](QJsonObject &a) { a.insert("format", 2); }).contains("format"));
        QVERIFY(altered([](QJsonObject &a) { a.remove("author"); }).contains("auteur"));
        QVERIFY(!Package::fromArchive("pas du JSON", &error));
        QVERIFY(!Package::fromArchive(QByteArray(4 * 1024 * 1024, ' '), &error));
        QVERIFY(error.contains("trop gros"));

        // Ce qu'on ne peut pas empaqueter (ni donc signer) : chemins hors du paquet, contenu trop gros, manifeste
        // invalide, contrat trop récent
        auto refused = [&](const QMap<QString, QByteArray> &f) {
            QString why;
            return Package::pack(f, seed, &why).isEmpty() ? why : QString();
        };
        QMap<QString, QByteArray> bad = files;
        bad.insert("../evil.js", "x");
        QVERIFY(refused(bad).contains("non permis"));
        bad = files;
        bad.insert("assets/sub/dir.png", "x");
        QVERIFY(refused(bad).contains("non permis"));
        bad = files;
        bad.insert("assets/big.bin", QByteArray(Package::MaxBytes, 'x'));
        QVERIFY(refused(bad).contains("trop gros"));
        bad = files;
        bad.remove("app.js");
        QVERIFY(refused(bad).contains("app.js"));
        bad = files;
        bad.insert("manifest.json", R"({"id": "Cocoban!", "name": "x", "version": 1, "api": 1})");
        QVERIFY(refused(bad).contains("identifiant"));
        bad.insert("manifest.json", R"({"id": "x", "name": "x", "version": 1, "api": 99})");
        QVERIFY(refused(bad).contains("plus récente"));
        QVERIFY(Package::pack(files, QByteArray()).isEmpty()); // pas de clé
    }

    // p2pchat --pack-app / --check-app (cf. packagetool.h) : un dossier empaqueté puis vérifié ; rien de ce qui ne
    // peut pas entrer dans le paquet n'est laissé de côté sans le dire
    void packageTool()
    {
        QTemporaryDir dir;
        const QString app = dir.filePath("app"), archive = dir.filePath("app.p2papp");
        QVERIFY(QDir().mkpath(app + "/assets"));
        const QMap<QString, QByteArray> files = Package::filesOf(":/apps/cocoban");
        for (auto it = files.cbegin(); it != files.cend(); ++it) {
            QFile f(app + "/" + it.key());
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(it.value());
        }
        QCOMPARE(Package::filesOf(app), files);
        const QByteArray seed = Ed25519::generateSeed();
        auto run = [](const std::function<int(QTextStream &, QTextStream &)> &tool, QString *out, QString *err) {
            out->clear();
            err->clear();
            QTextStream o(out), e(err);
            const int status = tool(o, e);
            o.flush();
            e.flush();
            return status;
        };
        QString out, err;
        auto pack = [&](QTextStream &o, QTextStream &e) { return PackageTool::pack(app, archive, seed, o, e); };
        auto check = [&](QTextStream &o, QTextStream &e) { return PackageTool::check(archive, o, e); };
        QCOMPARE(run(pack, &out, &err), 0);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(out.contains(Package::fingerprintOf(files)));
        QCOMPARE(run(check, &out, &err), 0);
        QVERIFY(out.contains("cocoban"));
        QVERIFY(out.contains(Package::fingerprintOf(files)));
        QVERIFY(out.contains(QString::fromLatin1(Ed25519::publicKey(seed).toHex())));

        // Archive modifiée après la signature : refusée
        {
            QFile f(archive);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
            f.close();
            QJsonObject inside = o.value("files").toObject();
            inside.insert("app.js", QString::fromLatin1(QByteArray("const app = {};").toBase64()));
            o.insert("files", inside);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(QJsonDocument(o).toJson());
        }
        QCOMPARE(run(check, &out, &err), 1);
        QVERIFY(out.isEmpty());
        QVERIFY2(err.contains("signature invalide"), qPrintable(err));
        QCOMPARE(run([&](QTextStream &o, QTextStream &e) { return PackageTool::check(dir.filePath("absent"), o, e); },
                     &out, &err), 1);

        // Ce qu'on ne peut pas empaqueter : une ressource trop grosse, un dossier dans assets/, pas de clé
        auto refused = [&](const QString &why) {
            return run(pack, &out, &err) == 1 && out.isEmpty() && err.contains(why);
        };
        {
            QFile big(app + "/assets/big.bin");
            QVERIFY(big.open(QIODevice::WriteOnly));
            big.write(QByteArray(Package::MaxBytes + 1, 'x'));
        }
        QVERIFY2(refused("assets/big.bin"), qPrintable(err));
        QVERIFY(err.contains("trop gros"));
        QVERIFY(QFile::remove(app + "/assets/big.bin"));
        QVERIFY(QDir().mkpath(app + "/assets/sub"));
        QVERIFY2(refused("dossier"), qPrintable(err));
        QVERIFY(QDir(app + "/assets/sub").removeRecursively());
        QCOMPARE(run(pack, &out, &err), 0);
        QCOMPARE(run([&](QTextStream &o, QTextStream &e) { return PackageTool::pack(app, archive, {}, o, e); },
                     &out, &err), 1);
        QVERIFY(err.contains("identité"));
    }

    // Les jeux installés : vérifiés à l'installation et à chaque chargement, une version par jeu, identifiants des
    // jeux intégrés réservés
    void libraryInstallsAndUninstalls()
    {
        QTemporaryDir dir;
        const QByteArray seed = Ed25519::generateSeed();
        QMap<QString, QByteArray> files = Package::filesOf(":/apps/mines");
        auto manifest = [&](const QString &id, int version) {
            QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
            m.insert("id", id);
            m.insert("name", "Démineur bis");
            m.insert("version", version);
            files.insert("manifest.json", QJsonDocument(m).toJson());
            return Package::pack(files, seed);
        };
        const QByteArray v1 = manifest("mines-bis", 1), v2 = manifest("mines-bis", 2);
        Library library(dir.path() + "/apps"); // dossier pas encore créé
        QSignalSpy changed(&library, &Library::changed);
        QVERIFY(library.installed().isEmpty());

        QString error;
        std::optional<Package> replaced;
        QVERIFY(library.check(v1, &error, &replaced));
        QVERIFY(!replaced);
        QVERIFY2(library.install(v1, &error), qPrintable(error));
        QCOMPARE(changed.size(), 1);
        QCOMPARE(library.installed().size(), 1);
        QCOMPARE(library.find("mines-bis")->version, 1);
        QCOMPARE(library.archive("mines-bis"), v1);
        QVERIFY(library.check(v2, &error, &replaced));
        QCOMPARE(replaced->version, 1);
        QVERIFY(library.install(v2));
        QCOMPARE(library.installed().size(), 1);
        QCOMPARE(library.find("mines-bis")->version, 2);

        // Retrouvés au lancement suivant, vérifiés : un fichier modifié ou renommé sur le disque est ignoré
        QVERIFY(Library(library.dir()).find("mines-bis"));
        QVERIFY(QFile::copy(library.dir() + "/mines-bis.p2papp", library.dir() + "/renamed.p2papp"));
        QFile f(library.dir() + "/other.p2papp");
        QVERIFY(f.open(QIODevice::WriteOnly));
        QByteArray tampered = manifest("other", 1);
        const int at = tampered.indexOf("\"signature\": \"") + 14; // un caractère de la signature, changé
        tampered[at] = tampered[at] == 'A' ? 'B' : 'A';
        f.write(tampered);
        f.close();
        QCOMPARE(Library(library.dir()).installed().size(), 1);

        // Un jeu intégré ne se remplace pas ; une archive illisible ne s'installe pas
        QVERIFY(!library.install(manifest("mines", 9), &error));
        QVERIFY(error.contains("intégré"));
        QVERIFY(!library.install("{}", &error));
        QVERIFY(!QFile::exists(library.dir() + "/mines.p2papp"));
        // Une sorte que cette version ne connaît pas : ni installée, ni chargée si elle est déjà sur le disque
        QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
        m.insert("id", "weekly");
        m.insert("kind", "weekly");
        files.insert("manifest.json", QJsonDocument(m).toJson());
        const QByteArray weekly = Package::pack(files, seed);
        QVERIFY(Package::fromArchive(weekly));
        QVERIFY(!library.check(weekly, &error));
        QVERIFY(error.contains("weekly"));
        QVERIFY(!library.install(weekly));
        QFile w(library.dir() + "/weekly.p2papp");
        QVERIFY(w.open(QIODevice::WriteOnly));
        w.write(weekly);
        w.close();
        QVERIFY(!Library(library.dir()).find("weekly"));
        QVERIFY(w.remove());

        QVERIFY(library.uninstall("mines-bis"));
        QVERIFY(!library.uninstall("mines-bis"));
        QVERIFY(library.installed().isEmpty());
        QVERIFY(library.archive("mines-bis").isEmpty());
        QCOMPARE(changed.size(), 3);
    }

    // Ce que la bibliothèque trouve sur le disque sans l'avoir écrit : seul le bon paquet est chargé, rien ne bloque
    void libraryIgnoresDamagedFiles_data()
    {
        QTest::addColumn<QString>("damage");
        for (const char *d : {"truncated", "empty", "tooBig", "reservedId", "directory", "unreadable"})
            QTest::newRow(d) << QString(d);
    }

    void libraryIgnoresDamagedFiles()
    {
        QFETCH(QString, damage);
        QTemporaryDir dir;
        const QByteArray seed = Ed25519::generateSeed();
        auto archiveOf = [&](const QString &id) {
            QMap<QString, QByteArray> files = Package::filesOf(":/apps/mines");
            QJsonObject m = QJsonDocument::fromJson(files.value("manifest.json")).object();
            m.insert("id", id);
            files.insert("manifest.json", QJsonDocument(m).toJson());
            return Package::pack(files, seed);
        };
        auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile f(dir.filePath(name));
            return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
        };
        QVERIFY(write("good.p2papp", archiveOf("good")));
        if (damage == "truncated") {
            const QByteArray a = archiveOf("truncated");
            QVERIFY(write("truncated.p2papp", a.left(a.size() / 2)));
        } else if (damage == "empty") {
            QVERIFY(write("empty.p2papp", {}));
        } else if (damage == "tooBig") { // valable, mais au-delà de la limite (des espaces après le JSON)
            QByteArray a = archiveOf("big");
            QVERIFY(Package::fromArchive(a));
            a += QByteArray(int(Package::MaxArchiveBytes) + 1 - int(a.size()), ' ');
            QVERIFY(write("big.p2papp", a));
        } else if (damage == "reservedId") { // bien signé, déposé à la main sous l'identifiant d'un jeu intégré
            QVERIFY(write("mines.p2papp", archiveOf("mines")));
        } else if (damage == "directory") {
            QVERIFY(QDir(dir.path()).mkdir("directory.p2papp"));
        } else if (damage == "unreadable") {
            QVERIFY(write("unreadable.p2papp", archiveOf("unreadable")));
            QFile f(dir.filePath("unreadable.p2papp"));
            // Windows : des droits Unix, seule la lecture seule existe (setPermissions refuse, ou le fichier reste
            // lisible) ; administrateur : lisible malgré tout
            if (!f.setPermissions(QFileDevice::Permissions()) || f.open(QIODevice::ReadOnly))
                QSKIP("fichier toujours lisible ici");
        }
        const Library library(dir.path());
        QCOMPARE(library.installed().size(), 1);
        QCOMPARE(library.installed().first().id, QString("good"));
        QFile(dir.filePath("unreadable.p2papp")).setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
};

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    // Les paquets écrivent dans la langue de l'interface : les textes attendus ici sont en français, quelle que soit
    // celle du système
    QLocale::setDefault(QLocale(QLocale::French, QLocale::France));
    TestScript t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_script.moc"
