#include "crypto.h"
#include "folderindex.h"
#include "ignorerules.h"
#include "syncpath.h"
#include "versionvector.h"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

using namespace FolderSync;

// Synchronisation de dossiers, étape 1 : chemins, versions, exclusions et index, sans disque ni réseau
class TestFolderIndex : public QObject
{
    Q_OBJECT

private:
    static FileEntry file(const QString &path, const QByteArray &content, qint64 modifiedMs = 1000)
    {
        FileEntry e;
        e.path = path;
        e.size = content.size();
        e.modifiedMs = modifiedMs;
        for (qint64 at = 0; at < content.size(); at += BlockBytes)
            e.blocks << QCryptographicHash::hash(content.mid(int(at), BlockBytes), QCryptographicHash::Sha256);
        return e;
    }

    static Version version(const QMap<QString, quint64> &counters)
    {
        QJsonObject o;
        for (auto it = counters.cbegin(); it != counters.cend(); ++it)
            o.insert(it.key(), QString::number(it.value()));
        return *Version::fromJson(o);
    }

private slots:
    // ---------------------------------------------------------------- Chemins

    void pathsAreChecked_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("canonical"); // vide : refusé

        QTest::newRow("simple") << "notes.txt" << "notes.txt";
        QTest::newRow("sous-dossiers") << "a/b/c.pdf" << "a/b/c.pdf";
        QTest::newRow("accents décomposés")
            << QString::fromUtf8("e\xcc\x81t\xc3\xa9.txt") << QString::fromUtf8("\xc3\xa9t\xc3\xa9.txt");
        QTest::newRow("espace au milieu") << "mes documents/a b.txt" << "mes documents/a b.txt";
        QTest::newRow("caché") << ".config/x" << ".config/x";
        QTest::newRow("vide") << "" << "";
        QTest::newRow("absolu") << "/etc/passwd" << "";
        QTest::newRow("remonte") << "../x" << "";
        QTest::newRow("remonte au milieu") << "a/../../x" << "";
        QTest::newRow("point") << "a/./b" << "";
        QTest::newRow("double barre") << "a//b" << "";
        QTest::newRow("barre finale") << "a/" << "";
        QTest::newRow("barre inverse") << "a\\..\\b" << "";
        QTest::newRow("lecteur Windows") << "C:/x" << "";
        QTest::newRow("deux-points") << "a:b" << "";
        QTest::newRow("contrôle") << QString("a\nb") << "";
        QTest::newRow("nul") << QString("a") + QChar(0) + "b" << "";
        QTest::newRow("sens d'écriture") << QString("photo") + QChar(0x202e) + "gpj.exe" << "";
        QTest::newRow("réservé") << "dossier/CON" << "";
        QTest::newRow("réservé avec extension") << "nul.txt" << "";
        QTest::newRow("pas réservé") << "console.txt" << "console.txt";
        QTest::newRow("point final") << "a." << "";
        QTest::newRow("espace finale") << "a /b" << "";
        QTest::newRow("interne") << ".p2pchat-versions/x" << "";
        QTest::newRow("interne en dessous") << "a/.P2PCHAT-tmp-1" << "";
        QTest::newRow("nom trop long") << QString(256, 'a') << "";
        QTest::newRow("nom au plus long") << QString(255, 'a') << QString(255, 'a');
        QTest::newRow("trop profond") << QString("a/").repeated(64) + "b" << "";
        QTest::newRow("chemin trop long") << QString(QString(200, 'a') + "/").repeated(6) + "b" << "";
    }

    void pathsAreChecked()
    {
        QFETCH(QString, path);
        QFETCH(QString, canonical);
        QString why;
        QCOMPARE(checkPath(path, &why), canonical);
        QCOMPARE(why.isEmpty(), !canonical.isEmpty());
    }

    void foldedPathsMatchAcrossCase()
    {
        QCOMPARE(foldedPath("Photos/Été.JPG"), foldedPath(QString::fromUtf8("photos/e\xcc\x81t\xc3\xa9.jpg")));
        QVERIFY(foldedPath("a.txt") != foldedPath("b.txt"));
    }

    // ---------------------------------------------------------------- Versions

    void versionsAreOrdered()
    {
        const Version a = version({{"A", 2}, {"B", 1}});
        QCOMPARE(a.compare(a), Version::Equal);
        QCOMPARE(a.compare(version({{"A", 1}, {"B", 1}})), Version::Newer);
        QCOMPARE(a.compare(version({{"A", 2}})), Version::Newer);
        QCOMPARE(a.compare(version({{"A", 2}, {"B", 1}, {"C", 1}})), Version::Older);
        QCOMPARE(a.compare(version({{"A", 1}, {"B", 2}})), Version::Concurrent);
        QCOMPARE(a.compare(version({{"C", 1}})), Version::Concurrent);
        QCOMPARE(Version().compare(Version()), Version::Equal);
        QCOMPARE(Version().compare(a), Version::Older);
        const Version m = a.merged(version({{"A", 1}, {"B", 5}, {"C", 3}}));
        QCOMPARE(m, version({{"A", 2}, {"B", 5}, {"C", 3}}));
        QCOMPARE(m.compare(a), Version::Newer);
    }

    void counterFollowsTheClock()
    {
        Version v;
        v.bump("A", 0);
        QCOMPARE(v.counter("A"), quint64(1));
        v.bump("A", 0);
        QCOMPARE(v.counter("A"), quint64(2));
        // Index perdu puis recréé : le compteur repart de l'heure, au-dessus des anciennes versions
        v.bump("A", 1'800'000'000);
        QCOMPARE(v.counter("A"), quint64(1'800'000'000));
        v.bump("A", 1'800'000'000);
        QCOMPARE(v.counter("A"), quint64(1'800'000'001));
    }

    void versionsAreReadSafely()
    {
        // Au-delà de 2^53 : du texte, sans perte
        const Version big = version({{"A", 18'000'000'000'000'000'000ull}});
        QCOMPARE(Version::fromJson(big.toJson())->counter("A"), 18'000'000'000'000'000'000ull);
        QVERIFY(!Version::fromJson(QJsonValue(3)));
        QVERIFY(!Version::fromJson(QJsonObject{{"A", 3}}));          // un nombre, pas du texte
        QVERIFY(!Version::fromJson(QJsonObject{{"A", "-1"}}));
        QVERIFY(!Version::fromJson(QJsonObject{{"A", "0"}}));
        QVERIFY(!Version::fromJson(QJsonObject{{"", "1"}}));
        QVERIFY(!Version::fromJson(QJsonObject{{QString(129, 'x'), "1"}}));
        QJsonObject many;
        for (int i = 0; i <= MaxVersionDevices; ++i)
            many.insert(QString::number(i), "1");
        QVERIFY(!Version::fromJson(many));
    }

    // ---------------------------------------------------------------- Exclusions

    void ignoreRules_data()
    {
        QTest::addColumn<QString>("rules");
        QTest::addColumn<QString>("path");
        QTest::addColumn<bool>("dir");
        QTest::addColumn<bool>("ignored");

        QTest::newRow("rien") << "" << "notes.txt" << false << false;
        QTest::newRow("défaut .DS_Store") << "" << "a/.DS_Store" << false << true;
        QTest::newRow("défaut casse") << "" << "THUMBS.DB" << false << true;
        QTest::newRow("défaut Office") << "" << "docs/~$rapport.docx" << false << true;
        QTest::newRow("défaut LibreOffice") << "" << ".~lock.budget.ods#" << false << true;
        QTest::newRow("interne toujours") << "!.p2pchat-versions" << ".p2pchat-versions" << true << true;
        QTest::newRow("nom partout") << "*.log" << "a/b/c.log" << false << true;
        QTest::newRow("nom, autre extension") << "*.log" << "a/b/c.txt" << false << false;
        QTest::newRow("étoile sans barre") << "/docs/*.pdf" << "docs/a/b.pdf" << false << false;
        QTest::newRow("ancré") << "/docs/*.pdf" << "docs/b.pdf" << false << true;
        QTest::newRow("ancré, pas ailleurs") << "/docs/*.pdf" << "x/docs/b.pdf" << false << false;
        QTest::newRow("double étoile") << "docs/**/*.pdf" << "docs/a/b/c.pdf" << false << true;
        QTest::newRow("double étoile, zéro dossier") << "docs/**/*.pdf" << "docs/c.pdf" << false << true;
        QTest::newRow("dossier seulement") << "cache/" << "cache" << true << true;
        QTest::newRow("dossier seulement, fichier") << "cache/" << "cache" << false << false;
        QTest::newRow("exception d'abord") << "!garder.log\n*.log" << "garder.log" << false << false;
        QTest::newRow("exception après") << "*.log\n!garder.log" << "garder.log" << false << true;
        QTest::newRow("exception aux défauts") << "!Thumbs.db" << "Thumbs.db" << false << false;
        QTest::newRow("point d'interrogation") << "?.txt" << "a.txt" << false << true;
        QTest::newRow("point d'interrogation, deux") << "?.txt" << "ab.txt" << false << false;
        QTest::newRow("caractères spéciaux") << "a+b(1).txt" << "a+b(1).txt" << false << true;
        QTest::newRow("casse comptée") << "*.LOG" << "a.log" << false << false;
        QTest::newRow("casse ignorée") << "(?i)*.LOG" << "a.log" << false << true;
        QTest::newRow("commentaire") << "# *.txt" << "a.txt" << false << false;
    }

    void ignoreRules()
    {
        QFETCH(QString, rules);
        QFETCH(QString, path);
        QFETCH(bool, dir);
        QFETCH(bool, ignored);
        QCOMPARE(IgnoreRules::parse(rules).ignores(path, dir), ignored);
    }

    void ignoreRulesAreBounded()
    {
        QStringList invalid;
        QString text = QString(MaxIgnoreLineLength + 1, 'x') + "\n";
        for (int i = 0; i < MaxIgnoreRules + 5; ++i)
            text += QStringLiteral("f%1\n").arg(i);
        const IgnoreRules rules = IgnoreRules::parse(text, &invalid);
        QCOMPARE(invalid.size(), 6); // la ligne trop longue, puis les règles en trop
        QVERIFY(rules.ignores("f0", false));
        QVERIFY(!rules.ignores(QStringLiteral("f%1").arg(MaxIgnoreRules + 2), false));
    }

    // ---------------------------------------------------------------- Index

    void localChangesAreNumbered()
    {
        Index index(Index::newFolderId(), "A");
        QVERIFY(Index::isFolderId(index.folderId()));
        QVERIFY(index.recordLocal(file("a.txt", "un"), 1000));
        QVERIFY(index.recordLocal(file("b.txt", "deux"), 1000));
        QCOMPARE(index.sequence(), quint64(2));
        QCOMPARE(index.entry("a.txt")->sequence, quint64(1));
        QCOMPARE(index.entry("a.txt")->version.counter("A"), quint64(1));

        // Même contenu, autre date : rien à annoncer
        QVERIFY(index.recordLocal(file("a.txt", "un", 5000), 2000));
        QCOMPARE(index.sequence(), quint64(2));
        QCOMPARE(index.entry("a.txt")->modifiedMs, qint64(5000));

        // Modifié : nouvelle version, nouveau numéro
        QVERIFY(index.recordLocal(file("a.txt", "un, modifié"), 3000));
        QCOMPARE(index.sequence(), quint64(3));
        QCOMPARE(index.entry("a.txt")->version.counter("A"), quint64(3)); // au moins l'heure (3 s)

        // Supprimé : reste dans l'index, marqué
        QVERIFY(index.recordDeleted("b.txt", 4000));
        QVERIFY(!index.recordDeleted("b.txt", 4000));
        QVERIFY(!index.recordDeleted("inconnu.txt", 4000));
        const FileEntry *b = index.entry("b.txt");
        QVERIFY(b->deleted);
        QVERIFY(b->blocks.isEmpty());
        QCOMPARE(b->sequence, quint64(4));
        QCOMPARE(b->version.compare(file("b.txt", "deux").version), Version::Newer);

        // Ce qu'un autre poste qui connaît l'index jusqu'au numéro 2 doit recevoir
        const QList<FileEntry> news = index.since(2, 100);
        QCOMPARE(news.size(), 2);
        QCOMPARE(news.at(0).path, QString("a.txt"));
        QCOMPARE(news.at(1).path, QString("b.txt"));
        QCOMPARE(index.since(2, 1).size(), 1);
        QVERIFY(index.since(4, 100).isEmpty());

        // Recréé : la version continue celle de la suppression
        const Version removed = b->version;
        QVERIFY(index.recordLocal(file("b.txt", "trois"), 5000));
        QVERIFY(!index.entry("b.txt")->deleted);
        QCOMPARE(index.entry("b.txt")->version.compare(removed), Version::Newer);
    }

    void indexIsBounded()
    {
        Index index(Index::newFolderId(), "A");
        for (int i = 0; i < MaxEntries; ++i)
            QVERIFY(index.recordLocal(file(QStringLiteral("f%1").arg(i), {}), 1000));
        QVERIFY(!index.recordLocal(file("en-trop", {}), 1000));
        QVERIFY(index.recordLocal(file("f0", "modifié"), 1000)); // un fichier connu : toujours
    }

    void indexIsSavedSealed()
    {
        QTemporaryDir dir;
        const QByteArray key = Crypto::randomBytes(32);
        Index index(Index::newFolderId(), "A");
        const QByteArray big(BlockBytes * 2 + 5, 'x');
        QVERIFY(index.recordLocal(file("grand.bin", big), 1000));
        QVERIFY(index.recordLocal(file("vide.txt", {}), 1000));
        QVERIFY(index.recordLocal(file("supprimé.txt", "x"), 1000));
        QVERIFY(index.recordDeleted("supprimé.txt", 2000));
        const QString path = dir.filePath("index/" + index.folderId());
        QVERIFY(index.save(path, key));
#ifdef Q_OS_UNIX // sous Windows, Qt ne lit pas les droits (ACL) sans qt_ntfs_permission_lookup
        QCOMPARE(QFile(path).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());
#endif
        QFile raw(path);
        QVERIFY(raw.open(QIODevice::ReadOnly));
        QVERIFY(!raw.readAll().contains("grand.bin"));
        raw.close();

        const auto back = Index::load(path, index.folderId(), key);
        QVERIFY(back);
        QCOMPARE(back->toJson(), index.toJson());
        QCOMPARE(back->entry("grand.bin")->blocks.size(), 3);
        QCOMPARE(back->sequence(), index.sequence());

        // Autre clé, autre dossier, fichier abîmé : illisible
        QString why;
        QVERIFY(!Index::load(path, index.folderId(), Crypto::randomBytes(32), &why));
        QVERIFY(!why.isEmpty());
        QVERIFY(!Index::load(path, Index::newFolderId(), key));
        QVERIFY(raw.open(QIODevice::ReadWrite));
        raw.seek(20);
        raw.write("!");
        raw.close();
        QVERIFY(!Index::load(path, index.folderId(), key));

        // Sans clé : en clair, et relu même avec une clé (le coffre ouvert après coup)
        QVERIFY(index.save(path, {}));
        QVERIFY(Index::load(path, index.folderId(), {}));
        QVERIFY(Index::load(path, index.folderId(), key));
        QVERIFY(!Index::load(path, Index::newFolderId(), key)); // en clair aussi, lié à son dossier

        // Chiffré, mais commençant par « { » (une fois sur 256) : pas pris pour un index en clair
        QByteArray sealed;
        for (int i = 0; i < 20000 && !sealed.startsWith('{'); ++i) {
            QVERIFY(index.save(path, key));
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadOnly));
            sealed = f.readAll();
        }
        QVERIFY(sealed.startsWith('{'));
        const auto lucky = Index::load(path, index.folderId(), key);
        QVERIFY(lucky);
        QCOMPARE(lucky->toJson(), index.toJson());
    }

    void remoteIndexIsKeptWithoutLists()
    {
        // L'index d'un autre poste : sans les listes d'empreintes (elles viennent à la demande), relu tel quel
        QTemporaryDir dir;
        Index local(Index::newFolderId(), "A");
        QVERIFY(local.recordLocal(file("grand.bin", QByteArray(BlockBytes * 2, 'g')), 1000));
        QVERIFY(local.recordLocal(file("vide.txt", {}), 1000));
        Index remote(local.folderId(), "A", local.epoch());
        for (const FileEntry &e : local.since(0, 100)) {
            const auto announced = FileEntry::fromJson(e.toJson(false));
            QVERIFY(announced);
            QVERIFY(announced->blocks.isEmpty());
            QVERIFY(remote.recordRemote(*announced));
        }
        QCOMPARE(remote.sequence(), local.sequence());
        const QString path = dir.filePath("distant");
        QVERIFY(remote.save(path, {}));
        const auto back = Index::load(path, local.folderId(), {});
        QVERIFY(back);
        QCOMPARE(back->entry("grand.bin")->blocksHash, local.entry("grand.bin")->blocksHash);
        QVERIFY(back->entry("grand.bin")->blocks.isEmpty());
        QCOMPARE(back->epoch(), local.epoch());
        // Une liste qui ne correspond pas à son empreinte : refusée
        QJsonObject forged = local.entry("grand.bin")->toJson();
        QJsonArray blocks = forged.value("b").toArray();
        blocks[0] = QString(QByteArray(32, 'z').toBase64());
        forged.insert("b", blocks);
        QVERIFY(!FileEntry::fromJson(forged));
        // Recréé chez l'autre poste : tout est oublié
        remote.reset(QString(16, 'a'));
        QCOMPARE(remote.size(), 0);
        QCOMPARE(remote.sequence(), quint64(0));
    }

    void hostileEntriesAreRefused_data()
    {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QJsonValue>("value");

        QTest::newRow("chemin remontant") << "p" << QJsonValue("../x");
        QTest::newRow("chemin non canonique") << "p" << QJsonValue(QString::fromUtf8("e\xcc\x81.txt"));
        QTest::newRow("version vide") << "v" << QJsonValue(QJsonObject());
        QTest::newRow("taille négative") << "s" << QJsonValue("-1");
        QTest::newRow("taille énorme") << "s" << QJsonValue(QString::number(MaxFileBytes + 1));
        QTest::newRow("morceaux en trop") << "b" << QJsonValue(QJsonArray{QString(QByteArray(32, 'a').toBase64()),
                                                                          QString(QByteArray(32, 'a').toBase64())});
        QTest::newRow("empreinte courte") << "b" << QJsonValue(QJsonArray{QString(QByteArray(31, 'a').toBase64())});
        QTest::newRow("numéro illisible") << "q" << QJsonValue("x");
    }

    void hostileEntriesAreRefused()
    {
        QFETCH(QString, field);
        QFETCH(QJsonValue, value);
        Index index(Index::newFolderId(), "A");
        QVERIFY(index.recordLocal(file("a.txt", "un"), 1000));
        QJsonObject o = index.entry("a.txt")->toJson();
        QVERIFY(FileEntry::fromJson(o));
        o.insert(field, value);
        QString why;
        QVERIFY(!FileEntry::fromJson(o, &why));
        QVERIFY(!why.isEmpty());
    }

    void hostileIndexIsRefused()
    {
        Index index(Index::newFolderId(), "A");
        QVERIFY(index.recordLocal(file("a.txt", "un"), 1000));
        QJsonObject root = QJsonDocument::fromJson(index.toJson()).object();
        QVERIFY(Index::fromJson(index.toJson()));
        // Une entrée en double, un numéro au-delà de celui de l'index, un autre format
        QJsonArray files = root.value("files").toArray();
        QJsonObject twice = root;
        twice.insert("files", QJsonArray{files.at(0), files.at(0)});
        QVERIFY(!Index::fromJson(QJsonDocument(twice).toJson()));
        QJsonObject ahead = root;
        ahead.insert("q", "0");
        QVERIFY(!Index::fromJson(QJsonDocument(ahead).toJson()));
        QJsonObject format = root;
        format.insert("format", 2);
        QVERIFY(!Index::fromJson(QJsonDocument(format).toJson()));
        QJsonObject folder = root;
        folder.insert("folder", "../x");
        QVERIFY(!Index::fromJson(QJsonDocument(folder).toJson()));
    }
};

QTEST_GUILESS_MAIN(TestFolderIndex)
#include "tst_folderindex.moc"
