#include "crypto.h"
#include "dailyboard.h"
#include "gamerecord.h"
#include "package.h"
#include "protocol.h"
#include "scriptrules.h"

#include <QDateTime>
#include <QTimeZone>
#include <QtTest>

using namespace Apps;

namespace {

const QString Onion = QString(56, 'a') + ".onion";

// Règles d'un jeu du jour pour les tests : le contenu publié dit son score (« rang;ms;résolu »), et quelques contenus
// font rendre à check ce qu'un paquet maladroit ou hostile pourrait rendre
const char Rules[] = R"JS(
const app = {
    day(day, ctx) { return { day: day }; },
    check(data, payload, ctx) {
        switch (payload) {
        case "texte": return "gagné";
        case "tableau": return [1, 2];
        case "rien": return null;
        case "rang-texte": return { solved: true, rank: "1", ms: 10 };
        case "résolu-nombre": return { solved: 1, rank: 1, ms: 10 };
        case "sans-ms": return { solved: true, rank: 1 };
        case "ms-texte": return { solved: true, rank: 1, ms: "10" };
        case "ms-énorme": return { solved: true, rank: 1, ms: 1e300 };
        case "ms-infini": return { solved: true, rank: 1, ms: Infinity };
        case "lève": throw new Error("cassé");
        }
        const p = payload.split(";");
        if (p.length !== 3)
            return null;
        return { solved: p[2] === "1", rank: Number(p[0]), ms: Number(p[1]) };
    },
};
)JS";

Package rulesPackage()
{
    Package p;
    p.id = "essai";
    p.name = "Essai";
    p.kind = "daily";
    p.source = QString::fromUtf8(Rules);
    return p;
}

qint64 noonOf(const QDate &day)
{
    return QDateTime(day, QTime(12, 0), QTimeZone::utc()).toMSecsSinceEpoch();
}

Event result(const QString &id, const QString &author, const QDate &day, const QString &payload, qint64 ts = 0)
{
    Event e;
    e.id = id;
    e.round = Daily::roundOf(day);
    e.kind = Daily::ResultKind;
    e.payload = payload;
    e.author = author;
    e.ts = ts ? ts : noonOf(day);
    return e;
}

QString ids(const QList<Daily::Result> &results)
{
    QStringList out;
    for (const Daily::Result &r : results)
        out << r.id;
    return out.join(',');
}

} // namespace

class TestApps : public QObject
{
    Q_OBJECT

private slots:
    // Un enregistrement de jeu signé : chaque champ compte, les noms et le contenu sont bornés
    void gameRecordsAreSigned()
    {
        const QByteArray seed = Crypto::randomBytes(32), key = Ed25519::publicKey(seed);
        const QJsonObject r = create(seed, Onion, "haze", "2026-12-01", "result", "1234;0,1", 1000);
        QVERIFY(isGame(r));
        QVERIFY(verify(r, key));
        QVERIFY(!verify(r, Ed25519::publicKey(Crypto::randomBytes(32))));
        QCOMPARE(game(r), QString("haze"));
        QCOMPARE(round(r), QString("2026-12-01"));
        QCOMPARE(kind(r), QString("result"));
        QCOMPARE(payload(r), QString("1234;0,1"));

        const QList<QPair<QString, QJsonValue>> changes{
            {"id", "autre"}, {"a", QString(56, 'b') + ".onion"}, {"gm", "lettro"}, {"rd", "2026-12-02"},
            {"k", "move"},   {"d", "1234;0,2"},                   {"ts", 1001},     {"s", "AAAA"}};
        for (const auto &[field, value] : changes) {
            QJsonObject forged = r;
            forged.insert(field, value);
            QVERIFY2(!verify(forged, key), qPrintable(field));
        }
        QJsonObject unsigned_ = r;
        unsigned_.remove("s");
        QVERIFY(!verify(unsigned_, key));

        // Noms : 1 à MaxNameLength caractères, en texte ; contenu en texte, MaxPayloadLength au plus
        const auto signedWith = [&](const QString &gm, const QString &rd, const QString &k, const QString &d) {
            return verify(create(seed, Onion, gm, rd, k, d, 1000), key);
        };
        QVERIFY(signedWith(QString(MaxNameLength, 'g'), "r", "k", ""));
        QVERIFY(!signedWith(QString(MaxNameLength + 1, 'g'), "r", "k", ""));
        QVERIFY(!signedWith("", "r", "k", ""));
        QVERIFY(!signedWith("g", "", "k", ""));
        QVERIFY(!signedWith("g", "r", "", ""));
        QVERIFY(!signedWith("g", QString(MaxNameLength + 1, 'r'), "k", ""));
        QVERIFY(signedWith("g", "r", "k", QString(MaxPayloadLength, 'd')));
        QVERIFY(!signedWith("g", "r", "k", QString(MaxPayloadLength + 1, 'd')));
        for (const QJsonValue &wrong : {QJsonValue(12), QJsonValue(true), QJsonValue(QJsonArray{"haze"})}) {
            QJsonObject forged = r;
            forged.insert("gm", wrong);
            QVERIFY(!verify(forged, key));
            forged = r;
            forged.insert("d", wrong);
            QVERIFY(!verify(forged, key));
        }
        QVERIFY(!isGame(QJsonObject{{"t", "msg"}}));
    }

    void packageIdsAndVersions()
    {
        for (const QString &id : {QString("a"), QString("haze"), QString("mon-jeu-2"), QString(32, 'x')})
            QVERIFY2(Package::isId(id), qPrintable(id));
        for (const QString &id : {QString(), QString(33, 'x'), QString("Haze"), QString("mon_jeu"), QString("jeu é"),
                                  QString("../x"), QString("haze\n"), QString("\nhaze"), QString("ha ze")})
            QVERIFY2(!Package::isId(id), qPrintable(id));

        const QString tag = "0123456789abcdef";
        QVERIFY(Package::isVersionTag(tag));
        QVERIFY(!Package::isVersionTag(tag.left(15)));
        QVERIFY(!Package::isVersionTag(tag + "0"));
        QVERIFY(!Package::isVersionTag("0123456789ABCDEF"));
        QVERIFY(!Package::isVersionTag("0123456789abcdeg"));

        QCOMPARE(Package::citedVersion(tag + ":coup"), tag);
        QCOMPARE(Package::citedVersion(tag + ":"), tag);
        QCOMPARE(Package::citedVersion(tag), QString());
        QCOMPARE(Package::citedVersion(tag + ";coup"), QString());
        QCOMPARE(Package::citedVersion("0123456789ABCDEF:coup"), QString());
        QCOMPARE(Package::citedVersion("coup"), QString());

        QString payload = tag + ":coup";
        QVERIFY(Package::stripPrefix(tag + ":", &payload));
        QCOMPARE(payload, QString("coup"));
        payload = "fedcba9876543210:coup";
        QVERIFY(!Package::stripPrefix(tag + ":", &payload)); // une autre version
        QCOMPARE(payload, QString("fedcba9876543210:coup"));
        QVERIFY(Package::stripPrefix(QString(), &payload)); // intégré : tout est à lui
        QCOMPARE(payload, QString("fedcba9876543210:coup"));

        // Identifiants réservés : les jeux intégrés et la plateforme
        const QStringList reserved = Package::reservedIds();
        QVERIFY(reserved.contains(Package::PlatformId));
        for (const QString &id : Package::builtInIds())
            QVERIFY(reserved.contains(id));
        QVERIFY(!Package::builtInIds().isEmpty());

        // Intégré : ne cite rien ; signé : les TagLength premiers chiffres de son empreinte
        const Package builtIn = *Package::builtIn(Package::builtInIds().first());
        QVERIFY(builtIn.versionTag().isEmpty() && builtIn.recordPrefix().isEmpty());
        const QByteArray archive =
            Package::pack(Package::filesOf(":/apps/" + builtIn.id), Crypto::randomBytes(32));
        QVERIFY(!archive.isEmpty());
        const std::optional<Package> signedOne = Package::fromArchive(archive);
        QVERIFY(signedOne);
        QVERIFY(Package::isVersionTag(signedOne->versionTag()));
        QCOMPARE(signedOne->versionTag(), signedOne->fingerprint.left(Package::TagLength));
        QCOMPARE(signedOne->recordPrefix(), signedOne->versionTag() + ":");
        QCOMPARE(Package::citedVersion(signedOne->recordPrefix() + "x"), signedOne->versionTag());
    }

    // Ce que check rend d'inattendu ne compte pas : seul {solved: booléen, rank: nombre, ms: nombre} fait un score
    void oddCheckReturnsAreRefused()
    {
        ScriptRules rules(rulesPackage(), "conversation");
        const QDate day(2026, 12, 1);
        const std::optional<Daily::Score> fine = rules.check(day, "2;5000;1");
        QVERIFY(fine);
        QVERIFY(fine->solved);
        QCOMPARE(fine->rank, 2);
        QCOMPARE(fine->ms, 5000);
        for (const QString &odd : QStringList{"texte", "tableau", "rien", "rang-texte", "résolu-nombre", "sans-ms", "ms-texte",
                                   "ms-infini", "n'importe quoi"})
            QVERIFY2(!rules.check(day, odd), qPrintable(odd));
        QVERIFY(rules.error().isEmpty());
        QVERIFY(!rules.check(day, "lève"));
        QVERIFY(rules.error().contains("cassé"));

        // Chrono hors de ce qu'un nombre JavaScript tient exactement, nul, négatif ou de plus d'un jour : refusé par
        // le tableau
        Daily::Board board(std::make_unique<ScriptRules>(rulesPackage(), "conversation"));
        QVERIFY(!board.score(day, "ms-énorme"));
        QVERIFY(!board.score(day, "1;0;1"));
        QVERIFY(!board.score(day, "1;-5;1"));
        QVERIFY(!board.score(day, QString("1;%1;1").arg(Daily::MaxResultMs + 1)));
        QVERIFY(board.score(day, QString("1;%1;1").arg(Daily::MaxResultMs)));
    }

    // Le meilleur résultat valable de chaque joueur, publié le jour même ; résolus d'abord, puis rang, chrono,
    // identifiant. Postes liés : un seul joueur
    void dailyResultsAreRanked()
    {
        const QDate day(2026, 12, 1);
        Daily::Board board(std::make_unique<ScriptRules>(rulesPackage(), "conversation"));
        const auto playerOf = [](const QString &onion) { return onion == "alice-2" ? QString("alice") : onion; };
        board.add(result("a1", "alice", day, "3;9000;1"));
        board.add(result("a2", "alice-2", day, "2;9000;1")); // son autre poste : meilleur rang
        board.add(result("b1", "bob", day, "2;4000;1"));
        board.add(result("c1", "carole", day, "1;1000;0")); // pas résolu : après
        board.add(result("d1", "denis", day, "2;4000;1"));  // ex aequo avec Bob : l'identifiant départage
        board.add(result("e1", "eve", day, "1;1000;1", noonOf(day.addDays(1)))); // publié le lendemain
        board.add(result("f1", "fred", day, "n'importe quoi"));
        Event move = result("g1", "gina", day, "1;1000;1");
        move.kind = "move"; // pas un résultat
        board.add(move);
        Event badDay = result("h1", "hugo", day, "1;1000;1");
        badDay.round = "hier";
        board.add(badDay);

        const QList<Daily::Result> ranked = board.results(day, playerOf);
        QCOMPARE(ids(ranked), QString("b1,d1,a2,c1"));
        QCOMPARE(ranked.at(2).player, QString("alice"));
        QCOMPARE(ranked.at(2).author, QString("alice-2"));
        QVERIFY(board.results(day.addDays(1), playerOf).isEmpty());

        board.clear();
        QVERIFY(board.results(day, playerOf).isEmpty());
    }

    // Série : jours consécutifs où au moins la moitié des joueurs a réussi ; la journée en cours ne la casse pas
    void streakCountsHalfOfThePlayers()
    {
        const QDate today(2026, 12, 10);
        Daily::Board board(std::make_unique<ScriptRules>(rulesPackage(), "conversation"));
        const auto self = [](const QString &onion) { return onion; };
        QCOMPARE(Daily::Board::needed(1), 1);
        QCOMPARE(Daily::Board::needed(3), 2);
        QCOMPARE(Daily::Board::needed(4), 2);

        // 3 joueurs : il en faut 2. Hier et avant-hier gagnés, le jour d'avant non (un seul), aujourd'hui pas encore
        for (const QDate &d : {today.addDays(-1), today.addDays(-2)}) {
            board.add(result("a" + d.toString(), "alice", d, "1;100;1"));
            board.add(result("b" + d.toString(), "bob", d, "1;100;1"));
        }
        board.add(result("a3", "alice", today.addDays(-3), "1;100;1"));
        board.add(result("b3", "bob", today.addDays(-3), "1;100;0")); // pas résolu
        board.add(result("a0", "alice", today, "1;100;1"));
        QCOMPARE(board.streak(today, 3, self), 2);
        board.add(result("b0", "bob", today, "1;100;1")); // aujourd'hui gagné : compté
        QCOMPARE(board.streak(today, 3, self), 3);
        QCOMPARE(board.streak(today, 5, self), 0); // 5 joueurs : il en faudrait 3
        QCOMPARE(board.streak(today.addDays(2), 3, self), 0); // un jour sans rien : série finie

        const QList<QDate> needed = board.neededDays(today);
        QCOMPARE(needed.first(), today);
        QVERIFY(needed.contains(today.addDays(-3)));
    }
};

QTEST_GUILESS_MAIN(TestApps)
#include "tst_apps.moc"
