// Pentest, axe 4 : un paquet hostile contre le bac à sable (cf. APP_PLATFORM.md, « The sandbox »).
// Le moteur JavaScript a des récursions natives (pile C++) qu'il ne surveille pas : sans parade, elles font planter toute
// l'application. Ce qui en reste (o.toString = String.prototype.charCodeAt…), le disjoncteur le désactive.
//
// Sonde pour explorer : P2P_PROBE='<corps de app.run(ctx)>' tst_hostileapp probe
#include "breaker.h"
#include "crypto.h"
#include "library.h"
#include "package.h"
#include "script.h"

#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

using Apps::Breaker;
using Apps::Package;
using Apps::Script;

namespace {

std::optional<QJsonValue> run(Script &s, const QString &body)
{
    if (!s.load("const app = { run: function (ctx) {" + body + "\n} };"))
        return std::nullopt;
    s.setContext({});
    return s.call("run");
}

// Un tableau imbriqué n fois, construit par le jeu lui-même
QString nested(int n)
{
    return QStringLiteral("var a = []; for (var i = 0; i < %1; ++i) a = [a]; ").arg(n);
}

QMap<QString, QByteArray> packageFiles(const QString &source)
{
    return {{"manifest.json", R"({"id": "hostile", "name": "Hostile", "version": 1, "api": 1, "kind": "free"})"},
            {"app.js", source.toUtf8()}};
}

QString read(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

} // namespace

class TestHostileApp : public QObject
{
    Q_OBJECT
private slots:
    void cleanup() { Breaker::stop(); }

    void nativeRecursionsAreStopped_data();
    void nativeRecursionsAreStopped();
    void removedFeatures();
    void sourceIsChecked();
    void wrappedFunctionsKeepTheirMeaning();
    void breakerDisablesAfterACrash();
    void breakerIgnoresBuiltInApps();
    void breakerSurvivesARealCrash();
    void crashForBreaker();
    void probe();
};

void TestHostileApp::nativeRecursionsAreStopped_data()
{
    QTest::addColumn<QString>("body");
    constexpr int Deep = 200000;
    // Tableaux imbriqués : join rappelle toString, qui rappelle join…
    QTest::newRow("tableau en texte") << nested(Deep) + "return String(a).length;";
    QTest::newRow("tableau lancé") << nested(Deep) + "throw a;"; // l'appel protégé en fait un texte
    // JSON.stringify natif : ni interruptible, ni linéaire (des secondes pour 40 000 niveaux sous Qt 5 et macOS)
    QTest::newRow("tableau rendu") << nested(Deep) + "return a;"; // l'application en fait du JSON
    QTest::newRow("tableau en JSON") << nested(40000) + "return JSON.stringify(a).length;";
    QTest::newRow("tableau par toJSON") << "var deep = function (n) { return n ? { toJSON: function () { return [deep(n - 1)]; } } : 1; }; "
                                           "return JSON.stringify(deep(100000));";
    QTest::newRow("tableau cyclique") << "var a = []; a.push(a); return JSON.stringify(a);";
    // Expressions régulières faites d'un texte : leur analyse est récursive
    QTest::newRow("RegExp") << "return new RegExp('('.repeat(200000) + ')'.repeat(200000)).test('');";
    QTest::newRow("match") << "return 'a'.match('('.repeat(200000) + ')'.repeat(200000));";
    QTest::newRow("search") << "return 'a'.search('('.repeat(200000) + ')'.repeat(200000));";
    // Fonctions natives qui se rappellent sans fin, sans aucune donnée imbriquée
    QTest::newRow("étiquette") << "var o = {}; Object.defineProperty(o, Symbol.toStringTag, "
                                  "{ get: Object.prototype.toString }); return String(o);";
    QTest::newRow("longueur") << "var o = {}; Object.defineProperty(o, 'length', { get: Array.prototype.join }); "
                                 "return Array.prototype.join.call(o);";
    QTest::newRow("join remplacé") << "var a = [1]; a.join = Array.prototype.toString; return String(a);";
    QTest::newRow("bind en chaîne") << "var c = Function.prototype.call; var f = function () { return 1; }; "
                                       "for (var i = 0; i < 200000; ++i) f = c.bind(f); return f();";
    // Ramasse-miettes de Qt 6.4 : pile de marquage trop petite pour une longue chaîne de fermetures (qFatal)
    QTest::newRow("fermetures") << "var f = function () { return 1; }; for (var i = 0; i < 200000; ++i) "
                                   "f = (function (g) { return function () { return g; }; })(f); "
                                   "var junk = []; for (var j = 0; j < 2000000; ++j) junk.push({ j: j }); return 1;";
}

void TestHostileApp::nativeRecursionsAreStopped()
{
    QFETCH(QString, body);
    Script s;
    QElapsedTimer t;
    t.start();
    const std::optional<QJsonValue> r = run(s, body);
    // Arrivé ici, l'application tient. Le jeu échoue (ou réussit, pour les fermetures), sans plus
    if (QString(QTest::currentDataTag()) != "fermetures")
        QVERIFY2(!r, QJsonDocument(QJsonArray{r.value_or(QJsonValue())}).toJson().constData());
    QVERIFY(t.elapsed() < 3 * Script::DefaultBudgetMs);
}

void TestHostileApp::removedFeatures()
{
    Script s;
    QCOMPARE(run(s, "return [typeof Proxy, typeof Reflect, typeof eval].join();")->toString(),
             QString("undefined,undefined,undefined"));
    // Du code fabriqué à l'exécution échapperait à la vérification du source
    for (const QString &body : {QString("return Function('return 1')();"),
                                QString("return (function () {}).constructor('return 1')();"),
                                QString("return Object.getPrototypeOf(function* () {}).constructor('yield 1')().next();")}) {
        QVERIFY(!run(s, body));
        QVERIFY2(s.error().contains("pas de code fabriqué"), qPrintable(s.error()));
    }
    // instanceof Function tient toujours
    QCOMPARE(run(s, "return (function () {}) instanceof Function;")->toBool(), true);
}

void TestHostileApp::sourceIsChecked()
{
    // Une expression régulière littérale est analysée avec le source, même dans du code jamais exécuté
    const QString deep = "if (false) { var r = /" + QString(60000, '(') + QString(60000, ')') + "/; }\n";
    Script s;
    QVERIFY(!s.load(deep + "const app = { ok: function () { return 1; } };"));
    QVERIFY2(s.error().contains("ligne 1") && s.error().contains("parenthèses"), qPrintable(s.error()));
    // Refusé dès l'installation
    QString error;
    QVERIFY(!Package::fromFiles(packageFiles(deep + "const app = {};"), &error));
    QVERIFY2(error.contains("app.js"), qPrintable(error));
    // Un source ordinaire, et beaucoup de parenthèses réparties sur plusieurs lignes
    QString lines;
    for (int i = 0; i < 100; ++i)
        lines += "var x" + QString::number(i) + " = ((((((1))))));\n";
    QVERIFY2(s.load(lines + "const app = { ok: function () { return /(a)(b)/.exec('ab')[2]; } };"), qPrintable(s.error()));
    QCOMPARE(s.call("ok")->toString(), QString("b"));
    QVERIFY(Script::checkSource(QString(Script::MaxGroups, '(')));
    QVERIFY(!Script::checkSource(QString(Script::MaxGroups + 1, '(')));
}

void TestHostileApp::wrappedFunctionsKeepTheirMeaning()
{
    Script s;
    const QString checks = R"JS(
        var f = function (a, b) { return this.k + a + b; };
        return [
            [[1, [2, 3]], 4].join("-"), [1, 2].join(), [].join(), String([1, [2, [3]]]), [null, undefined, 1].join(),
            Object.prototype.toString.call(null), Object.prototype.toString.call([]), ({}).toString(),
            f.bind({ k: 1 }, 2)(3), f.bind({ k: "a" })("b", "c"),
            new RegExp("a+", "g").flags, RegExp("x").source, new RegExp(/y/i).flags, /a/ instanceof RegExp,
            RegExp.prototype.constructor === RegExp, "abc".match("b").index, "abc".search("c"),
            "a1b2".replace(new RegExp("[0-9]", "g"), "_"), "a,b".split(/,/).length
        ];)JS";
    const QJsonArray r = run(s, checks)->toArray();
    const QJsonArray expected{"1,2,3-4", "1,2", "", "1,2,3", ",,1", "[object Null]", "[object Array]",
                              "[object Object]", 6, "abc", "g", "x", "i", true, true, 1, 2, "a_b_", 2};
    QCOMPARE(r, expected);

    // JSON.stringify, recopié avant d'être écrit (cf. script.cpp) : le même texte que le natif
    const QString json = R"JS(
        var calls = 0;
        var deep = [];
        for (var i = 0; i < 200; ++i) deep = [deep];
        var withToJSON = { a: { toJSON: function (key) { ++calls; return "clé " + key; } } };
        var r = [
            JSON.stringify({ b: 1, a: [1, "x", null, true, undefined, function () {}], c: undefined, d: { e: {} } }),
            JSON.stringify([new Number(3), new String("s"), new Boolean(false), NaN, Infinity, -0]),
            JSON.stringify(withToJSON),
            JSON.stringify({ a: 1, b: { a: 2, c: 3 } }, ["a", "b"]),
            JSON.stringify({ a: 1, b: [2, 3] }, function (k, v) { return typeof v === "number" ? v * 10 : v; }),
            JSON.stringify({ a: [1] }, null, 2),
            JSON.stringify(undefined) === undefined, JSON.stringify(function () {}) === undefined,
            JSON.stringify("é\n\"q"), JSON.stringify(deep).length,
            calls
        ];
        // Un toJSON hérité, posé par le jeu : appelé une fois par objet, pas de nouveau sur la copie
        var seen = 0;
        Object.defineProperty(Object.prototype, "toJSON", { configurable: true, value: function () { ++seen; return 7; } });
        r.push(JSON.stringify({ x: 1 }), seen);
        delete Object.prototype.toJSON;
        return r;)JS";
    const std::optional<QJsonValue> j = run(s, json);
    QVERIFY2(j, qPrintable(s.error()));
    const QJsonArray expectedJson{R"({"b":1,"a":[1,"x",null,true,null,null],"d":{"e":{}}})",
                                  R"([3,"s",false,null,null,0])",
                                  R"({"a":"clé a"})",
                                  R"({"a":1,"b":{"a":2}})",
                                  R"({"a":10,"b":[20,30]})",
                                  "{\n  \"a\": [\n    1\n  ]\n}",
                                  true, true,
                                  "\"é\\n\\\"q\"", 402,
                                  1,
                                  "7", 1};
    QCOMPARE(j->toArray(), expectedJson);
}

void TestHostileApp::breakerDisablesAfterACrash()
{
    QTemporaryDir dir;
    QVERIFY(Breaker::start(dir.path()).isEmpty());
    const QByteArray seed = Ed25519::generateSeed();
    const QByteArray archive =
        Package::pack(packageFiles("const app = { run: function (w, ctx) { return ctx.isWord(w); } };"), seed);
    std::optional<Package> p = Package::fromArchive(archive);
    QVERIFY(p && !p->fingerprint.isEmpty());

    // Pendant un appel du paquet, son empreinte est dans le témoin ; après, plus rien
    const QString running = dir.filePath("running");
    QString during;
    Script s;
    s.setWordCheck([&](const QString &) {
        during = read(running);
        return true;
    });
    QVERIFY2(s.load(*p), qPrintable(s.error()));
    s.setContext({});
    QCOMPARE(s.call("run", {"mot"})->toBool(), true);
    QCOMPARE(during, p->fingerprint + "\tHostile\n");
    QCOMPARE(read(running), QString());

    // Plantage pendant un appel : le témoin reste plein. Au démarrage suivant, le paquet est désactivé
    QFile witness(running);
    QVERIFY(witness.open(QIODevice::WriteOnly));
    witness.write((p->fingerprint + "\tHostile\n").toUtf8());
    witness.close();
    QCOMPARE(Breaker::start(dir.path()), QStringList{"Hostile"});
    QCOMPARE(read(running), QString());
    QVERIFY(Breaker::isDisabled(p->fingerprint));
    Script refused;
    QVERIFY(!refused.load(*p));
    QVERIFY2(refused.error().contains("désactivé"), qPrintable(refused.error()));
    // Toujours désactivé au démarrage d'après, sans nouvel avertissement
    QVERIFY(Breaker::start(dir.path()).isEmpty());
    QVERIFY(Breaker::isDisabled(p->fingerprint));

    // Réinstallé : on lui refait confiance
    Apps::Library library(dir.filePath("apps"));
    QString error;
    QVERIFY2(library.install(archive, &error), qPrintable(error));
    QVERIFY(!Breaker::isDisabled(p->fingerprint));
    Script again;
    QVERIFY2(again.load(*p), qPrintable(again.error()));
    QVERIFY(Breaker::start(dir.path()).isEmpty());
    QVERIFY(!Breaker::isDisabled(p->fingerprint));
}

void TestHostileApp::breakerIgnoresBuiltInApps()
{
    // Notre code : un plantage venu d'ailleurs pendant son calcul ne le désactive pas
    QTemporaryDir dir;
    Breaker::start(dir.path());
    const std::optional<Package> builtIn = Package::builtIn("mines");
    QVERIFY(builtIn && builtIn->fingerprint.isEmpty());
    QString during = "pas appelé";
    Script s;
    s.setWordCheck([&](const QString &) {
        during = read(dir.filePath("running"));
        return true;
    });
    QVERIFY(s.load("const app = { run: function (ctx) { return ctx.isWord('a'); } };"));
    s.setContext({});
    QVERIFY(s.call("run"));
    QCOMPARE(during, QString());
    QVERIFY(Script().load(*builtIn));
}

// Un vrai plantage, dans un processus à part (ce test relancé) : le témoin désigne le coupable au démarrage suivant
void TestHostileApp::breakerSurvivesARealCrash()
{
    QTemporaryDir dir;
    QProcess child;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("P2P_BREAKER_CRASH", dir.path());
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), {"crashForBreaker"});
    QVERIFY(child.waitForFinished(120000));
    QVERIFY2(child.exitStatus() == QProcess::CrashExit || child.exitCode() != 0, child.readAll().constData());
    QCOMPARE(Breaker::start(dir.path()), QStringList{"Hostile"});
}

// Le processus de breakerSurvivesARealCrash : un paquet signé dont le chargement plante (récursion native)
void TestHostileApp::crashForBreaker()
{
    if (!qEnvironmentVariableIsSet("P2P_BREAKER_CRASH"))
        QSKIP("seulement dans le processus de breakerSurvivesARealCrash");
    Breaker::start(qEnvironmentVariable("P2P_BREAKER_CRASH"));
    const std::optional<Package> p = Package::fromArchive(Package::pack(
        packageFiles("var o = {}; o.toString = String.prototype.charCodeAt; String(o);\nconst app = {};"),
        Ed25519::generateSeed()));
    QVERIFY(p);
    Script s;
    s.load(*p);
    QFAIL("le chargement aurait dû planter");
}

// Exploration : le corps de app.run(ctx) dans P2P_PROBE ; le temps, la mémoire, le résultat ou l'erreur
void TestHostileApp::probe()
{
    if (!qEnvironmentVariableIsSet("P2P_PROBE"))
        QSKIP("P2P_PROBE absent");
    Script s;
    const qint64 before = Script::processMemory();
    QElapsedTimer t;
    t.start();
    const std::optional<QJsonValue> r = run(s, qEnvironmentVariable("P2P_PROBE"));
    const qint64 ms = t.elapsed();
    QString out = r ? QString::fromUtf8(QJsonDocument(QJsonArray{*r}).toJson(QJsonDocument::Compact)) : "erreur : " + s.error();
    if (out.size() > 3000)
        out = out.left(3000) + QStringLiteral("… (%1 caractères)").arg(out.size());
    qInfo().noquote() << QStringLiteral("%1 ms, +%2 Mo : %3").arg(ms).arg((Script::processMemory() - before) >> 20).arg(out);
}

QTEST_GUILESS_MAIN(TestHostileApp)
#include "tst_hostileapp.moc"
