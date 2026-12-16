#include "crypto.h"
#include "protocol.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QtTest>

#include <cmath>

#include <limits>

using namespace Protocol;

class TestProtocol : public QObject
{
    Q_OBJECT

private slots:
    void onionValidation_data()
    {
        QTest::addColumn<QString>("onion");
        QTest::addColumn<bool>("valid");
        QTest::newRow("v3") << QString(56, 'a') + ".onion" << true;
        QTest::newRow("chiffres base32") << QString(28, '2') + QString(28, '7') + ".onion" << true;
        QTest::newRow("v2 (16 caractères)") << QString(16, 'a') + ".onion" << false;
        QTest::newRow("57 caractères") << QString(57, 'a') + ".onion" << false;
        QTest::newRow("majuscules") << QString(56, 'A') + ".onion" << false;
        QTest::newRow("chiffre hors base32") << QString(55, 'a') + "1.onion" << false;
        QTest::newRow("sans suffixe") << QString(56, 'a') << false;
        QTest::newRow("suffixe en trop") << QString(56, 'a') + ".onion.com" << false;
        QTest::newRow("vide") << QString() << false;
        // « $ » accepte un retour à la ligne final : les validations s'ancrent à la fin du texte (« \z »)
        QTest::newRow("retour à la ligne final") << QString(56, 'a') + ".onion\n" << false;
    }

    void onionValidation()
    {
        QFETCH(QString, onion);
        QFETCH(bool, valid);
        QCOMPARE(isValidOnion(onion), valid);
    }

    // Code collé (invitation, liaison) : retrouvé dans le texte autour, malgré les coupures des messageries
    void pastedCodesAreDecoded()
    {
        const QJsonObject o{{"v", 3}, {"k", "secret"}, {"o", QString(56, 'a') + ".onion"}};
        const QString code = Protocol::encodeCode("ESSAI-", o);
        QVERIFY(code.startsWith("ESSAI-"));
        QVERIFY(!code.contains('='));
        QCOMPARE(Protocol::decodeCode("ESSAI-", code), o);
        QString cut = code;
        for (int i = 20; i < cut.size(); i += 21)
            cut.insert(i, i % 2 ? "\r\n" : " ");
        QCOMPARE(Protocol::decodeCode("ESSAI-", "Voici le code : " + cut + ". À bientôt !"), o);
        QCOMPARE(Protocol::decodeCode("ESSAI-", "(" + code + ")"), o);
        QVERIFY(Protocol::decodeCode("AUTRE-", code).isEmpty());
        QVERIFY(Protocol::decodeCode("ESSAI-", "ESSAI-").isEmpty());
        QVERIFY(Protocol::decodeCode("ESSAI-", "ESSAI-!!!").isEmpty());
        QVERIFY(Protocol::decodeCode("ESSAI-", "ESSAI-" + code.mid(6, 10)).isEmpty()); // tronqué
        QVERIFY(Protocol::decodeCode("ESSAI-", QString()).isEmpty());
    }

    void hexDigestValidation()
    {
        const QString digest(64, 'a');
        QVERIFY(Protocol::isHexDigest(digest));
        QVERIFY(!Protocol::isHexDigest(digest + "\n"));
        QVERIFY(!Protocol::isHexDigest(digest.left(63)));
        QVERIFY(!Protocol::isHexDigest(QString(64, 'A')));
    }

    void missingFeatures()
    {
        QCOMPARE(Protocol::missingFeatures(Protocol::Version), QStringList());
        QCOMPARE(Protocol::missingFeatures(4),
                 QStringList({"les citations", "les images", "les réactions", "les GIF animés", "les fichiers",
                              "les exclusions et le renouvellement du secret",
                              "les invitations directes et le nom des conversations",
                              "les messages modifiés ou supprimés", "les avatars",
                              "l'avatar des conversations", "les postes liés", "les jeux"}));
        const QString v11("les exclusions et le renouvellement du secret"),
            v12("les invitations directes et le nom des conversations"), v13("les messages modifiés ou supprimés"),
            v14("les avatars"), v15("l'avatar des conversations"), v16("les postes liés"),
            v19("les jeux");
        QCOMPARE(Protocol::missingFeatures(7), QStringList({"les GIF animés", "les fichiers", v11, v12, v13, v14, v15, v16, v19}));
        QCOMPARE(Protocol::missingFeatures(9), QStringList({v11, v12, v13, v14, v15, v16, v19})); // la 10 n'apporte rien de visible
        QCOMPARE(Protocol::missingFeatures(11), QStringList({v12, v13, v14, v15, v16, v19}));
        QCOMPARE(Protocol::missingFeatures(12), QStringList({v13, v14, v15, v16, v19}));
        QCOMPARE(Protocol::missingFeatures(13), QStringList({v14, v15, v16, v19}));
        QCOMPARE(Protocol::missingFeatures(14), QStringList({v15, v16, v19}));
        QCOMPARE(Protocol::missingFeatures(15), QStringList({v16, v19}));
        QCOMPARE(Protocol::missingFeatures(18), QStringList({v19}));
    }

    void nicknamesLoseControlCharacters()
    {
        QCOMPARE(cleanNick(QString("Alice\x1b]52;c;aGk=\x07")), QString("Alice]52;c;aGk="));
        QCOMPARE(cleanNick(QString("a") + QChar(0) + "PATH=x"), QString("aPATH=x"));
        QCOMPARE(cleanNick(QString("b") + QChar(0x9b) + "c" + QChar(0x2028)), QString("bc"));
        QCOMPARE(cleanNick("Élodie ✨"), QString("Élodie ✨"));
        QCOMPARE(cleanNick(QString(100, 'n')).size(), MaxNickLength);
    }

    void recordsAreBoundToTheirGroup()
    {
        const QByteArray seed = Ed25519::generateSeed(), other = Ed25519::generateSeed();
        const QString g(64, 'a'), h(64, 'b');
        QJsonObject m = Message::create(seed, QString(56, 'x') + ".onion", "X", "bonjour", 1000);
        QCOMPARE(Message::groupBinding(m, Ed25519::publicKey(seed), g), Message::Binding::Missing);
        Message::bindToGroup(m, seed, g);
        QVERIFY(Message::verify(m, Ed25519::publicKey(seed))); // "s" inchangée : lisible par les versions précédentes
        QCOMPARE(Message::groupBinding(m, Ed25519::publicKey(seed), g), Message::Binding::Bound);
        QCOMPARE(Message::groupBinding(m, Ed25519::publicKey(seed), h), Message::Binding::Foreign);
        QCOMPARE(Message::groupBinding(m, Ed25519::publicKey(other), g), Message::Binding::Foreign);
        m.insert("id", "autre");
        QCOMPARE(Message::groupBinding(m, Ed25519::publicKey(seed), g), Message::Binding::Foreign);
    }

    void base64()
    {
        const QByteArray raw("\xfb\xff\x00\x01", 4);
        const QString enc = toB64(raw);
        QVERIFY(!enc.contains('+') && !enc.contains('/') && !enc.contains('='));
        QCOMPARE(fromB64(enc), raw);
        QCOMPARE(fromB64(QJsonValue(enc)), raw);
        QCOMPARE(fromB64(QJsonValue(42)), QByteArray()); // pas une chaîne
    }

    void messageIsSignedAndVerifiable()
    {
        const QByteArray seed = Ed25519::generateSeed();
        const QString onion = QString(56, 'b') + ".onion";
        const QJsonObject m = Message::create(seed, onion, "Bob", "Bonjour", 1700000000123);
        QCOMPARE(m.value("t").toString(), QString("msg"));
        QCOMPARE(m.value("a").toString(), onion);
        QCOMPARE(m.value("n").toString(), QString("Bob"));
        QCOMPARE(m.value("x").toString(), QString("Bonjour"));
        QCOMPARE(Message::timestamp(m), qint64(1700000000123));
        QCOMPARE(Message::id(m).size(), 44);
        QVERIFY(Message::verify(m, Ed25519::publicKey(seed)));
        QVERIFY(!Message::verify(m, Ed25519::publicKey(Ed25519::generateSeed())));

        // Deux messages identiques gardent des identifiants différents
        QVERIFY(Message::id(Message::create(seed, onion, "Bob", "Bonjour", 1700000000123)) != Message::id(m));
    }

    void contentIdCoversEveryField()
    {
        const QByteArray seed = Ed25519::generateSeed(), key = Ed25519::publicKey(seed);
        const QString onion = QString(56, 'b') + ".onion";
        const QJsonObject file{{"n", "a.txt"}, {"z", 3}, {"m", "text/plain"}, {"h", QString(64, 'a')},
                               {"c", QJsonArray{QString(64, 'b')}}};
        const QJsonObject m = Message::create(seed, onion, "Bob", "Bonjour", 1700000000123, {"cité", "image", file});
        QVERIFY(Message::hasContentId(m));
        QVERIFY(Message::isIntact(m, key));
        // Relu du JSON, ou sorti de l'historique ("t" retiré, "mine" ajouté) : toujours conforme
        QJsonObject stored = QJsonDocument::fromJson(QJsonDocument(m).toJson()).object();
        stored.remove("t");
        stored.insert("mine", true);
        QVERIFY(Message::isIntact(stored, key));
        // Un champ retiré ou changé, une pièce jointe dont la signature ne vaut rien
        for (const char *k : {"nc", "a", "n", "x", "ts", "r", "sr", "img", "si", "f", "sf"}) {
            QJsonObject o = m;
            o.remove(QLatin1String(k));
            QVERIFY2(!Message::isIntact(o, key), k);
            o.insert(QLatin1String(k), "autre");
            QVERIFY2(!Message::isIntact(o, key), k);
        }
        // Un champ d'un autre enregistrement ajouté : il passerait pour une réaction, une modification ou un jeu
        for (const char *k : {"re", "ed", "gm", "del", "on", "m", "rd", "k", "d"}) {
            QJsonObject o = m;
            o.insert(QLatin1String(k), "");
            QVERIFY2(!Message::isIntact(o, key), k);
        }
        // Ancien identifiant : rien à vérifier
        QJsonObject old = m;
        old.insert("id", QString(24, 'a'));
        QVERIFY(!Message::hasContentId(old));
        QVERIFY(Message::isIntact(old, key));
    }

    void timestampIsValidated_data()
    {
        QTest::addColumn<QJsonValue>("ts");
        QTest::addColumn<bool>("accepted");
        QTest::addColumn<qint64>("read");
        const qint64 now = 1700000000000;
        QTest::newRow("normale") << QJsonValue(double(now)) << true << now;
        QTest::newRow("zéro") << QJsonValue(0.0) << true << qint64(0);
        QTest::newRow("un jour d'avance") << QJsonValue(double(now + Message::MaxClockSkewMs)) << true
                                          << now + Message::MaxClockSkewMs;
        QTest::newRow("trop d'avance") << QJsonValue(double(now + Message::MaxClockSkewMs + 1)) << false
                                       << now + Message::MaxClockSkewMs + 1;
        QTest::newRow("absente") << QJsonValue(QJsonValue::Undefined) << false << qint64(0);
        QTest::newRow("null") << QJsonValue(QJsonValue::Null) << false << qint64(0);
        QTest::newRow("chaîne") << QJsonValue(QString::number(now)) << false << qint64(0);
        QTest::newRow("booléen") << QJsonValue(true) << false << qint64(0);
        QTest::newRow("négative") << QJsonValue(-1.0) << false << qint64(0);
        QTest::newRow("énorme") << QJsonValue(1e300) << false << qint64(0);
        QTest::newRow("au-delà de 2^53") << QJsonValue(double(Message::MaxTimestampMs) * 2) << false << qint64(0);
        QTest::newRow("infinie") << QJsonValue(std::numeric_limits<double>::infinity()) << false << qint64(0);
    }

    void timestampIsValidated()
    {
        QFETCH(QJsonValue, ts);
        QFETCH(bool, accepted);
        QFETCH(qint64, read);
        QJsonObject m{{"id", "i"}, {"a", "a"}, {"n", "n"}, {"x", "x"}};
        if (!ts.isUndefined())
            m.insert("ts", ts);
        QCOMPARE(Message::wellFormed(m, 1700000000000), accepted);
        QCOMPARE(Message::timestamp(m), read); // jamais de conversion hors plage (UBSan la signalerait)
    }

    void timestampSurvivesJson()
    {
        // Ce qu'un correspondant peut réellement envoyer : du texte JSON, parfois hors plage
        for (const QByteArray &text : {QByteArray(R"({"id":"i","ts":1e400})"), QByteArray(R"({"id":"i","ts":-1e400})"),
                                       QByteArray(R"({"id":"i","ts":"1700000000000"})")}) {
            const QJsonObject m = QJsonDocument::fromJson(text).object();
            QVERIFY(!Message::wellFormed(m, 1700000000000));
            QCOMPARE(Message::timestamp(m), qint64(0));
        }
    }

    void jsonIntegerStaysInRange()
    {
        QCOMPARE(Protocol::jsonInteger(QJsonValue(1700000000123.0)), qint64(1700000000123));
        QCOMPARE(Protocol::jsonInteger(QJsonValue(0.0)), qint64(0));
        QCOMPARE(Protocol::jsonInteger(QJsonValue(double(Message::MaxTimestampMs))), Message::MaxTimestampMs);
        // Hors plage ou d'un autre type : 0, jamais une conversion indéfinie
        for (const QJsonValue &v : {QJsonValue(1e300), QJsonValue(-1.0), QJsonValue(9.3e18), QJsonValue(std::nan("")),
                                    QJsonValue(double(Message::MaxTimestampMs) + 2), QJsonValue("1700000000000"),
                                    QJsonValue(true), QJsonValue(QJsonArray{1}), QJsonValue()})
            QCOMPARE(Protocol::jsonInteger(v), qint64(0));
        const QJsonObject parsed = QJsonDocument::fromJson(R"({"a":1e400,"b":-1e400})").object();
        QCOMPARE(Protocol::jsonInteger(parsed.value("a")), qint64(0));
        QCOMPARE(Protocol::jsonInteger(parsed.value("b")), qint64(0));
    }

    void tamperingIsDetected_data()
    {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("identifiant") << "id" << QJsonValue("autre");
        QTest::newRow("auteur") << "a" << QJsonValue(QString(56, 'c') + ".onion");
        QTest::newRow("pseudo") << "n" << QJsonValue("Mallory");
        QTest::newRow("texte") << "x" << QJsonValue("Bonsoir");
        QTest::newRow("heure") << "ts" << QJsonValue(1700000000124.0);
        QTest::newRow("signature") << "s" << QJsonValue(toB64(QByteArray(64, 'x')));
    }

    void tamperingIsDetected()
    {
        QFETCH(QString, field);
        QFETCH(QJsonValue, value);
        const QByteArray seed = Ed25519::generateSeed();
        QJsonObject m = Message::create(seed, QString(56, 'b') + ".onion", "Bob", "Bonjour", 1700000000123);
        m.insert(field, value);
        QVERIFY(!Message::verify(m, Ed25519::publicKey(seed)));
    }

    void unsignedMessageIsRejected()
    {
        const QByteArray seed = Ed25519::generateSeed();
        QJsonObject m = Message::create(seed, QString(56, 'b') + ".onion", "Bob", "x", 1);
        m.remove("s");
        QVERIFY(!Message::verify(m, Ed25519::publicKey(seed)));
    }

    void replyIsSigned()
    {
        const QByteArray seed = Ed25519::generateSeed();
        const QByteArray key = Ed25519::publicKey(seed);
        const QString onion = QString(56, 'b') + ".onion";
        const QJsonObject m = Message::create(seed, onion, "Bob", "d'accord", 5, {"id-cite", {}, {}});
        QVERIFY(Message::verify(m, key));
        QCOMPARE(Message::verifiedReplyTo(m, key), QString("id-cite"));
        QVERIFY(Message::verifiedReplyTo(m, Ed25519::publicKey(Ed25519::generateSeed())).isEmpty());

        // Un relais ne peut ni changer la citation ni en ajouter une
        QJsonObject changed = m;
        changed["r"] = "autre";
        QVERIFY(Message::verify(changed, key)); // le message reste authentique…
        QVERIFY(Message::verifiedReplyTo(changed, key).isEmpty()); // …mais la citation est ignorée
        QJsonObject added = Message::create(seed, onion, "Bob", "x", 5);
        added["r"] = "id-cite";
        added["sr"] = m.value("sr"); // signature d'un autre message
        QVERIFY(Message::verifiedReplyTo(added, key).isEmpty());
        // La retirer est possible : le message redevient un message ordinaire
        QJsonObject removed = m;
        removed.remove("r");
        QVERIFY(Message::verify(removed, key));
        QVERIFY(Message::verifiedReplyTo(removed, key).isEmpty());
    }

    void replyIsReadableByPreviousVersions()
    {
        // Les versions précédentes vérifient "s" sur ces six parties, sans regarder "r" ni "sr"
        const QByteArray seed = Ed25519::generateSeed();
        const QJsonObject m = Message::create(seed, "a", "n", "x", 42, {"cite", {}, {}});
        const QByteArray legacy = Crypto::pack({"p2pchat-msg-v1", Message::id(m).toUtf8(), "a", "n", "x", "42"});
        QCOMPARE(Message::signingBytes(m), legacy);
        QVERIFY(Ed25519::verify(Ed25519::publicKey(seed), legacy, fromB64(m.value("s"))));

        const QJsonObject plain{{"id", "i"}, {"a", "a"}, {"n", "n"}, {"x", "x"}, {"ts", 42.0}};
        QVERIFY(!Message::create(seed, "a", "n", "x", 1).contains("sr"));
        QVERIFY(Message::verifiedReplyTo(plain, Ed25519::publicKey(seed)).isEmpty());
        QCOMPARE(Message::create(seed, "a", "n", "x", 1, {QString(100, 'r'), {}, {}}).value("r").toString().size(),
                 Message::MaxIdLength);
    }

    void imageIsSigned()
    {
        const QByteArray seed = Ed25519::generateSeed();
        const QByteArray key = Ed25519::publicKey(seed);
        const QString onion = QString(56, 'b') + ".onion";
        const QByteArray image("\xff\xd8 faux jpeg", 12);
        const QJsonObject m = Message::create(seed, onion, "Bob", QString(), 5, {QString(), image, {}});
        QVERIFY(Message::verify(m, key));
        QCOMPARE(Message::verifiedImage(m, key), image);
        // Sans légende : les versions précédentes voient un texte explicite, nous une légende vide
        QCOMPARE(m.value("x").toString(), Message::ImagePlaceholder);
        QCOMPARE(Message::caption(m, true), QString());
        QCOMPARE(Message::caption(m, false), Message::ImagePlaceholder); // image refusée : on montre le texte
        const QJsonObject captioned = Message::create(seed, onion, "Bob", "Regardez", 5, {QString(), image, {}});
        QCOMPARE(Message::caption(captioned, true), QString("Regardez"));

        // Image remplacée, ou signature reprise d'un autre message : refusée
        QJsonObject swapped = m;
        swapped["img"] = toB64("autre image");
        QVERIFY(Message::verify(swapped, key));
        QVERIFY(Message::verifiedImage(swapped, key).isEmpty());
        QJsonObject stolen = Message::create(seed, onion, "Bob", "x", 6);
        stolen["img"] = m.value("img");
        stolen["si"] = m.value("si");
        QVERIFY(Message::verifiedImage(stolen, key).isEmpty());
        QVERIFY(Message::verifiedImage(m, Ed25519::publicKey(Ed25519::generateSeed())).isEmpty());
        QVERIFY(!Message::create(seed, onion, "Bob", "x", 6).contains("img"));
    }

    void fileIsSigned()
    {
        const QByteArray seed = Ed25519::generateSeed();
        const QByteArray key = Ed25519::publicKey(seed);
        const QString onion = QString(56, 'b') + ".onion";
        const QJsonObject fileInfo{{"n", "rapport.pdf"}, {"z", 10.0}, {"m", "application/pdf"},
                                   {"h", toB64(QByteArray(32, 'h'))}, {"c", QJsonArray{toB64(QByteArray(32, 'c'))}}};
        const QJsonObject m = Message::create(seed, onion, "Bob", QString(), 5, {QString(), {}, fileInfo});
        QVERIFY(Message::verify(m, key)); // lisible par les versions précédentes…
        QVERIFY(m.value("x").toString().startsWith(QStringLiteral("📎 rapport.pdf, 10 octets"))); // …avec ce texte
        QCOMPARE(Message::caption(m, true), QString());
        const auto info = Message::verifiedFile(m, key);
        QVERIFY(info);
        QCOMPARE(info->name, QString("rapport.pdf"));
        QVERIFY(!Message::verifiedFile(m, Ed25519::publicKey(Ed25519::generateSeed())));

        // Rien de la fiche ne peut être changé en route
        for (const char *name : {"n", "z", "m", "h", "c"}) {
            const QString field = QString::fromLatin1(name);
            QJsonObject tampered = m;
            QJsonObject f = fileInfo;
            f[field] = field == "z" ? QJsonValue(11.0)
                       : field == "c" ? QJsonValue(QJsonArray{toB64(QByteArray(32, 'd'))})
                       : field == "h" ? QJsonValue(toB64(QByteArray(32, 'i')))
                                      : QJsonValue("autre");
            tampered["f"] = f;
            QVERIFY2(!Message::verifiedFile(tampered, key), qPrintable(field));
        }
        QJsonObject noSig = m;
        noSig.remove("sf");
        QVERIFY(!Message::verifiedFile(noSig, key));
        QVERIFY(!Message::verifiedFile(Message::create(seed, onion, "Bob", "x", 5), key));
    }

    void extraFieldsAreNotSigned()
    {
        // "t" et "mine" sont ajoutés ou retirés en route (historique local) : la signature tient
        const QByteArray seed = Ed25519::generateSeed();
        QJsonObject m = Message::create(seed, QString(56, 'b') + ".onion", "Bob", "x", 1);
        m.remove("t");
        m.insert("mine", true);
        QVERIFY(Message::verify(m, Ed25519::publicKey(seed)));
    }
};

QTEST_GUILESS_MAIN(TestProtocol)
#include "tst_protocol.moc"
