#include "folderindex.h"
#include "folderscanner.h"
#include "ignorerules.h"
#include "syncpath.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace FolderSync;

// Synchronisation de dossiers, étape 1 : ce que le scanner trouve dans un vrai dossier
class TestFolderScanner : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_tmp;
    QString m_root;
    qint64 m_clock = 1'700'000'000'000; // dates des fichiers, toujours différentes

    QString write(const QString &path, const QByteArray &content)
    {
        const QString full = QDir(m_root).filePath(path);
        QDir().mkpath(QFileInfo(full).absolutePath());
        QFile f(full);
        if (!f.open(QIODevice::WriteOnly))
            return {};
        f.write(content);
        f.flush(); // sinon la fermeture écrirait après la date choisie, et la remettrait à l'heure
        m_clock += 10'000;
        f.setFileTime(QDateTime::fromMSecsSinceEpoch(m_clock), QFileDevice::FileModificationTime);
        return full;
    }

    static QStringList paths(const QList<FileEntry> &entries)
    {
        QStringList out;
        for (const FileEntry &e : entries)
            out << e.path;
        out.sort();
        return out;
    }

    static QStringList refusedPaths(const ScanResult &r)
    {
        QStringList out;
        for (const Refusal &x : r.refused)
            out << x.path;
        out.sort();
        return out;
    }

    // Un passage complet, appliqué à l'index
    ScanResult pass(Index &index, const IgnoreRules &rules = IgnoreRules())
    {
        const ScanResult r = Scanner::scan(m_root, index, rules);
        Scanner::apply(index, r, QDateTime::currentMSecsSinceEpoch());
        return r;
    }

private slots:
    void init()
    {
        m_tmp = std::make_unique<QTemporaryDir>();
        m_root = m_tmp->filePath("dossier");
        QVERIFY(Scanner::prepare(m_root));
    }

    void filesAreFoundAndHashed()
    {
        const QByteArray big = QByteArray(BlockBytes * 2, 'a') + "fin";
        write("grand.bin", big);
        write("vide.txt", {});
        write("a/b/c.txt", "profond");
        Index index(Index::newFolderId(), "A");
        const ScanResult r = pass(index);
        QVERIFY(r.error.isEmpty());
        QVERIFY(r.complete);
        QCOMPARE(paths(r.changed), (QStringList{"a/b/c.txt", "grand.bin", "vide.txt"}));
        QCOMPARE(r.files, 3);
        QCOMPARE(r.hashedBytes, qint64(big.size() + 7));
        const FileEntry *e = index.entry("grand.bin");
        QCOMPARE(e->size, qint64(big.size()));
        QCOMPARE(e->blocks.size(), 3);
        QCOMPARE(e->blocks.at(0), QCryptographicHash::hash(big.left(BlockBytes), QCryptographicHash::Sha256));
        QCOMPARE(e->blocks.at(2), QCryptographicHash::hash(QByteArray("fin"), QCryptographicHash::Sha256));
        QVERIFY(index.entry("vide.txt")->blocks.isEmpty());
        // La marque du dossier n'est pas un fichier synchronisé
        QVERIFY(!index.entry(MarkerName));
    }

    void onlyChangesAreRead()
    {
        write("a.txt", "un");
        write("b.txt", "deux");
        Index index(Index::newFolderId(), "A");
        pass(index);
        const quint64 sequence = index.sequence();

        // Rien n'a changé : rien n'est relu
        ScanResult r = pass(index);
        QVERIFY(r.changed.isEmpty());
        QCOMPARE(r.hashedBytes, qint64(0));
        QCOMPARE(index.sequence(), sequence);

        // Modifié, ajouté, supprimé
        write("a.txt", "un, modifié");
        write("c.txt", "trois");
        QVERIFY(QFile::remove(QDir(m_root).filePath("b.txt")));
        r = pass(index);
        QCOMPARE(paths(r.changed), (QStringList{"a.txt", "c.txt"}));
        QCOMPARE(r.deleted, QStringList{"b.txt"});
        QCOMPARE(r.hashedBytes, qint64(QByteArray("un, modifié").size() + 5));
        QVERIFY(index.entry("b.txt")->deleted);
        QCOMPARE(index.sequence(), sequence + 3);

        // Réenregistré à l'identique : relu, mais rien à annoncer
        write("c.txt", "trois");
        r = pass(index);
        QCOMPARE(paths(r.changed), QStringList{"c.txt"});
        QCOMPARE(index.sequence(), sequence + 3);
    }

    void unmountedFolderDeletesNothing()
    {
        write("a.txt", "un");
        Index index(Index::newFolderId(), "A");
        pass(index);
        // La marque a disparu (disque démonté, dossier remplacé) : rien n'est parcouru, rien n'est supprimé
        QVERIFY(QFile::remove(QDir(m_root).filePath(MarkerName)));
        QVERIFY(QFile::remove(QDir(m_root).filePath("a.txt")));
        ScanResult r = pass(index);
        QVERIFY(!r.error.isEmpty());
        QVERIFY(r.deleted.isEmpty());
        QVERIFY(!index.entry("a.txt")->deleted);
        // Le dossier lui-même a disparu
        QVERIFY(QDir(m_root).removeRecursively());
        r = pass(index);
        QVERIFY(!r.error.isEmpty());
        QVERIFY(r.deleted.isEmpty());
    }

    void cancelledScanDeletesNothing()
    {
        write("a.txt", "un");
        write("b.txt", "deux");
        Index index(Index::newFolderId(), "A");
        pass(index);
        QVERIFY(QFile::remove(QDir(m_root).filePath("a.txt")));
        write("c.txt", QByteArray(BlockBytes * 3, 'c'));
        int asked = 0;
        const ScanResult r = Scanner::scan(m_root, index, IgnoreRules(), [&asked] { return ++asked > 3; });
        QVERIFY(!r.complete);
        QVERIFY(r.deleted.isEmpty());
    }

    void ignoredFilesAreLeftAlone()
    {
        write("garder.txt", "oui");
        write("journal.log", "non");
        write("cache/gros.bin", "non");
        write("docs/.DS_Store", "non");
        write(".p2pchat-versions/ancien.txt", "interne");
        write("a/.p2pchat-tmp-123", "interne");
        write(IgnoreFileName, "*.log\ncache/\n");
        Index index(Index::newFolderId(), "A");
        QStringList invalid;
        const IgnoreRules rules = IgnoreRules::forFolder(m_root, &invalid);
        QVERIFY(invalid.isEmpty());
        ScanResult r = pass(index, rules);
        QCOMPARE(paths(r.changed), QStringList{"garder.txt"});
        QVERIFY(r.refused.isEmpty());

        // Connu de l'index, puis laissé de côté et effacé : pas annoncé supprimé (les autres postes le gardent)
        Index known(Index::newFolderId(), "A");
        pass(known);
        QVERIFY(known.entry("journal.log"));
        QVERIFY(QFile::remove(QDir(m_root).filePath("journal.log")));
        QVERIFY(QDir(QDir(m_root).filePath("cache")).removeRecursively());
        r = pass(known, rules);
        QVERIFY(r.deleted.isEmpty());
        QVERIFY(!known.entry("journal.log")->deleted);
        QVERIFY(!known.entry("cache/gros.bin")->deleted);
    }

    void caseTwinsKeepTheKnownOne()
    {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        QSKIP("système de fichiers insensible à la casse");
#else
        write("Notes.txt", "connu");
        Index index(Index::newFolderId(), "A");
        pass(index);
        write("notes.txt", "nouveau"); // "notes.txt" vient après "Notes.txt" : l'ordre seul ne suffit pas
        write("nOTES.TXT", "nouveau aussi");
        ScanResult r = pass(index);
        QVERIFY(r.changed.isEmpty());
        QCOMPARE(refusedPaths(r), (QStringList{"nOTES.TXT", "notes.txt"}));
        // Aucun n'est connu : le premier dans l'ordre alphabétique
        write("B.txt", "1");
        write("b.txt", "2");
        r = pass(index);
        QCOMPARE(paths(r.changed), QStringList{"B.txt"});
        QVERIFY(refusedPaths(r).contains("b.txt"));
#endif
    }

    void unsafeNamesAreRefused()
    {
#ifdef Q_OS_WIN
        QSKIP("ces noms ne peuvent pas être créés sous Windows");
#else
        write("a:b.txt", "deux-points");
        write("CON.txt", "réservé");
        write("fin.", "point final");
        write("mauvais:dossier/dedans.txt", "sous un dossier refusé");
        write("ok.txt", "ok");
        Index index(Index::newFolderId(), "A");
        const ScanResult r = pass(index);
        QCOMPARE(paths(r.changed), QStringList{"ok.txt"});
        QCOMPARE(refusedPaths(r), (QStringList{"CON.txt", "a:b.txt", "fin.", "mauvais:dossier"}));
        for (const Refusal &x : r.refused)
            QVERIFY2(!x.reason.isEmpty(), qPrintable(x.path));
#endif
    }

    void decomposedNamesAreRefusedOutsideMacOS()
    {
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
        QSKIP("macOS retrouve les noms quelle que soit leur forme Unicode");
#else
        write(QString::fromUtf8("e\xcc\x81t\xc3\xa9.txt"), "décomposé");
        Index index(Index::newFolderId(), "A");
        const ScanResult r = pass(index);
        QVERIFY(r.changed.isEmpty());
        QCOMPARE(r.refused.size(), 1);
#endif
    }

    void linksAreNotFollowed()
    {
#ifdef Q_OS_WIN
        QSKIP("liens symboliques : droits d'administrateur sous Windows");
#else
        QTemporaryDir outside;
        QFile secret(outside.filePath("secret.txt"));
        QVERIFY(secret.open(QIODevice::WriteOnly));
        secret.write("hors du dossier");
        secret.close();
        QVERIFY(QFile::link(secret.fileName(), QDir(m_root).filePath("lien.txt")));
        QVERIFY(QFile::link(outside.path(), QDir(m_root).filePath("lien-dossier")));
        write("vrai.txt", "ok");
        Index index(Index::newFolderId(), "A");
        const ScanResult r = pass(index);
        QCOMPARE(paths(r.changed), QStringList{"vrai.txt"});
        QCOMPARE(refusedPaths(r), (QStringList{"lien-dossier", "lien.txt"}));
#endif
    }

    void unreadableFolderDeletesNothingBelow()
    {
#ifdef Q_OS_UNIX
        write("prive/a.txt", "un");
        write("b.txt", "deux");
        Index index(Index::newFolderId(), "A");
        pass(index);
        const QString prive = QDir(m_root).filePath("prive");
        QVERIFY(QFile::setPermissions(prive, QFileDevice::Permissions()));
        if (QDir(prive).isReadable()) { // root lit tout
            QFile::setPermissions(prive, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            QSKIP("lancé avec les droits de root");
        }
        const ScanResult r = pass(index);
        QFile::setPermissions(prive, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QVERIFY(r.complete);
        QVERIFY(r.deleted.isEmpty());
        QCOMPARE(refusedPaths(r), QStringList{"prive"});
        QVERIFY(!index.entry("prive/a.txt")->deleted);
#else
        QSKIP("droits Unix");
#endif
    }
};

QTEST_GUILESS_MAIN(TestFolderScanner)
#include "tst_folderscanner.moc"
