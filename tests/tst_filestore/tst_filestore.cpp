#include "crypto.h"
#include "filestore.h"
#include "protocol.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QtTest>

#include <algorithm>

using namespace Files;

class TestFileStore : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dir;
    int m_counter = 0;

    QString source(const QString &name, const QByteArray &content)
    {
        QDir().mkpath(m_dir.filePath("sources"));
        const QString path = m_dir.filePath("sources/" + name);
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(content);
        return path;
    }

    QString newStoreDir() { return m_dir.filePath(QStringLiteral("store%1").arg(++m_counter)); }

    static QByteArray randomBytes(int n) { return Crypto::randomBytes(n); }

    static void age(const QString &path, qint64 ms)
    {
        QFile f(path);
        if (f.open(QIODevice::ReadWrite))
            f.setFileTime(QDateTime::currentDateTime().addMSecs(-ms), QFileDevice::FileModificationTime);
    }

    // Chaque test tourne deux fois : magasin en clair, puis chiffré (cf. initTestCase_data)
    static QByteArray key()
    {
        QFETCH_GLOBAL(QByteArray, key);
        return key;
    }

    static QStringList filesIn(const FileStore &store) { return QDir(store.dir()).entryList(QDir::Files); }

    // Contenu en clair d'un fichier complet
    QByteArray contentOf(const FileStore &store, const QString &id)
    {
        const QString out = m_dir.filePath(QStringLiteral("export%1").arg(++m_counter));
        if (!store.exportTo(id, out))
            return {};
        QFile f(out);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }

private slots:
    void initTestCase_data()
    {
        QTest::addColumn<QByteArray>("key");
        QTest::newRow("en clair") << QByteArray();
        QTest::newRow("chiffré") << QByteArray(32, 'k');
    }

    void importComputesFingerprints()
    {
        FileStore store(newStoreDir(), key());
        const QByteArray content = randomBytes(2 * ChunkBytes + 1234);
        QString error;
        const auto info = store.import(source("rapport final.pdf", content), &error);
        QVERIFY2(info, qPrintable(error));
        QCOMPARE(info->name, QString("rapport final.pdf"));
        QCOMPARE(info->size, qint64(content.size()));
        QCOMPARE(info->sha256, QCryptographicHash::hash(content, QCryptographicHash::Sha256));
        QCOMPARE(info->chunkCount(), 3);
        QCOMPARE(info->chunkSize(0), qint64(ChunkBytes));
        QCOMPARE(info->chunkSize(2), qint64(1234));
        QCOMPARE(info->chunkSize(3), qint64(0));
        QCOMPARE(info->chunkHashes.at(2), QCryptographicHash::hash(content.mid(2 * ChunkBytes), QCryptographicHash::Sha256));
        QCOMPARE(info->mime, QString("application/pdf"));

        QVERIFY(store.has(info->id()));
        QCOMPARE(store.complete(), QStringList({info->id()}));
        QCOMPARE(contentOf(store, info->id()), content);
#ifndef Q_OS_WIN
        // Sous Windows, Qt ne fait que simuler ces droits Unix (seul l'attribut lecture seule compte) : la
        // confidentialité y vient des droits d'accès du dossier de l'utilisateur
        for (const QString &name : filesIn(store))
            QCOMPARE(QFile(store.dir() + "/" + name).permissions() & (QFile::ReadOther | QFile::ReadGroup),
                     QFile::Permissions());
#endif
        QCOMPARE(store.readChunk(info->id(), 1), content.mid(ChunkBytes, ChunkBytes));
        QCOMPARE(store.received(info->id()).count(true), 3);
        QCOMPARE(store.info(info->id())->sha256, info->sha256);

        // Même contenu, autre nom : même fichier dans le magasin
        const auto again = store.import(source("copie.pdf", content));
        QCOMPARE(again->id(), info->id());
        QCOMPARE(store.complete().size(), 1);
    }

    void importLimits()
    {
        FileStore store(newStoreDir(), key());
        QString error;
        QVERIFY(!store.import(m_dir.filePath("absent.txt"), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!store.import(source("vide.txt", {}), &error));
        QVERIFY(error.contains("vide"));
        // 100 Mo + 1 octet (fichier creux : rien n'est écrit sur le disque)
        const QString big = source("gros.bin", {});
        QFile f(big);
        QVERIFY(f.open(QIODevice::ReadWrite) && f.resize(MaxFileBytes + 1));
        f.close();
        QVERIFY(!store.import(big, &error));
        QVERIFY(error.contains("100 Mo"));
        QVERIFY(store.complete().isEmpty());
        QVERIFY(QDir(store.dir()).entryList(QDir::Files).isEmpty()); // pas de copie abandonnée
    }

    void infoRoundTripAndValidation()
    {
        FileStore store(newStoreDir(), key());
        const FileInfo info = *store.import(source("a.txt", randomBytes(ChunkBytes + 1)));
        const auto back = FileInfo::fromJson(info.toJson());
        QVERIFY(back);
        QCOMPARE(back->id(), info.id());
        QCOMPARE(back->chunkHashes, info.chunkHashes);
        QCOMPARE(back->mime, QString("text/plain"));

        auto tampered = [&](const QString &key, const QJsonValue &value) {
            QJsonObject o = info.toJson();
            o[key] = value;
            return FileInfo::fromJson(o);
        };
        QVERIFY(!tampered("z", 5.0));                            // taille incompatible avec le nombre de morceaux
        QVERIFY(!tampered("z", double(MaxFileBytes + 1)));       // trop gros
        QVERIFY(!tampered("z", 1.5));                            // pas un entier
        QVERIFY(!tampered("z", 0.0));
        QVERIFY(!tampered("h", Protocol::toB64("court")));       // empreinte invalide
        QVERIFY(!tampered("c", QJsonArray{Protocol::toB64("x"), Protocol::toB64("y")}));
        QCOMPARE(tampered("m", "<script>")->mime, QString("application/octet-stream"));
        QCOMPARE(tampered("n", "../../.bashrc")->name, QString("bashrc"));
    }

    void downloadInAnyOrderAndResume()
    {
        FileStore author(newStoreDir(), key());
        const QByteArray content = randomBytes(5 * ChunkBytes + 77);
        const FileInfo info = *author.import(source("video.mp4", content));
        const QString id = info.id();

        const QString dir = newStoreDir();
        {
            FileStore receiver(dir, key());
            QVERIFY(!receiver.has(id));
            QCOMPARE(receiver.writeChunk(id, 0, author.readChunk(id, 0)), FileStore::ChunkResult::Unknown);
            QVERIFY(receiver.begin(info));
            QCOMPARE(receiver.received(id).count(true), 0);
            // Rien de réservé d'avance sur le disque : l'annonce seule ne coûte rien
            const QStringList parts = filesIn(receiver).filter(".part");
            QCOMPARE(parts.size(), 1);
            QCOMPARE(QFileInfo(receiver.dir() + '/' + parts.first()).size(), qint64(0));
            for (int i : {4, 1, 5}) // dans le désordre
                QCOMPARE(receiver.writeChunk(id, i, author.readChunk(id, i)), FileStore::ChunkResult::Accepted);
            QCOMPARE(receiver.writeChunk(id, 1, author.readChunk(id, 1)), FileStore::ChunkResult::Duplicate);
            // Un fichier en cours peut déjà fournir les morceaux reçus
            QCOMPARE(receiver.readChunk(id, 4), author.readChunk(id, 4));
            QVERIFY(receiver.readChunk(id, 0).isEmpty());
            QVERIFY(!receiver.has(id));
        }
        // Redémarrage : la reprise repart des morceaux déjà reçus
        FileStore receiver(dir, key());
        QVERIFY(receiver.begin(info)); // ne repart pas de zéro
        const QBitArray have = receiver.received(id);
        QCOMPARE(have.count(true), 3);
        QVERIFY(have.testBit(4) && have.testBit(1) && have.testBit(5) && !have.testBit(0));
        QCOMPARE(receiver.writeChunk(id, 0, author.readChunk(id, 0)), FileStore::ChunkResult::Accepted);
        QCOMPARE(receiver.writeChunk(id, 2, author.readChunk(id, 2)), FileStore::ChunkResult::Accepted);
        QCOMPARE(receiver.writeChunk(id, 3, author.readChunk(id, 3)), FileStore::ChunkResult::Completed);
        QVERIFY(receiver.has(id));
        QCOMPARE(contentOf(receiver, id), content);
        QVERIFY(filesIn(receiver).filter(".part").isEmpty());
        QCOMPARE(receiver.writeChunk(id, 0, author.readChunk(id, 0)), FileStore::ChunkResult::Duplicate);
    }

    void badChunksAreRejected()
    {
        FileStore author(newStoreDir(), key());
        const FileInfo info = *author.import(source("doc.odt", randomBytes(2 * ChunkBytes)));
        FileStore receiver(newStoreDir(), key());
        QVERIFY(receiver.begin(info));
        const QString id = info.id();
        QByteArray forged = author.readChunk(id, 0);
        forged[100] = char(forged[100] ^ 1);
        QCOMPARE(receiver.writeChunk(id, 0, forged), FileStore::ChunkResult::Rejected);
        QCOMPARE(receiver.writeChunk(id, 0, author.readChunk(id, 0).left(10)), FileStore::ChunkResult::Rejected);
        QCOMPARE(receiver.writeChunk(id, 0, author.readChunk(id, 1)), FileStore::ChunkResult::Rejected); // mauvais rang
        QCOMPARE(receiver.writeChunk(id, 7, author.readChunk(id, 0)), FileStore::ChunkResult::Rejected);
        QCOMPARE(receiver.writeChunk(id, -1, author.readChunk(id, 0)), FileStore::ChunkResult::Rejected);
        QCOMPARE(receiver.received(id).count(true), 0);
        // Le bon morceau passe toujours
        QCOMPARE(receiver.writeChunk(id, 0, author.readChunk(id, 0)), FileStore::ChunkResult::Accepted);
    }

    void inconsistentAnnouncementIsDropped()
    {
        // Annonce piégée : empreintes de morceaux justes, empreinte du fichier entier fausse
        FileStore author(newStoreDir(), key());
        FileInfo info = *author.import(source("piege.bin", randomBytes(ChunkBytes + 10)));
        const QString realId = info.id();
        info.sha256 = QCryptographicHash::hash("autre chose", QCryptographicHash::Sha256);
        FileStore receiver(newStoreDir(), key());
        QVERIFY(receiver.begin(info));
        QCOMPARE(receiver.writeChunk(info.id(), 0, author.readChunk(realId, 0)), FileStore::ChunkResult::Accepted);
        QCOMPARE(receiver.writeChunk(info.id(), 1, author.readChunk(realId, 1)), FileStore::ChunkResult::FalseSheet);
        QVERIFY(!receiver.has(info.id()));
        QVERIFY(QDir(receiver.dir()).entryList(QDir::Files).isEmpty()); // tout est effacé
    }

    void sanitizeName_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("expected");
        QTest::newRow("ordinaire") << "Compte rendu.pdf" << "Compte rendu.pdf";
        QTest::newRow("chemin unix") << "../../.bashrc" << "bashrc";
        QTest::newRow("chemin windows") << "C:\\Windows\\system32\\evil.dll" << "evil.dll";
        QTest::newRow("interdits") << "a<b>c:d\"e|f?g*h.txt" << "a_b_c_d_e_f_g_h.txt";
        QTest::newRow("contrôle") << QString("nom\nfaux\t.txt") << "nom_faux_.txt";
        QTest::newRow("points finaux") << "fichier.txt. . ." << "fichier.txt";
        QTest::newRow("réservé") << "CON.txt" << "_CON.txt";
        QTest::newRow("réservé sans extension") << "nul" << "_nul";
        QTest::newRow("vide") << "" << "fichier";
        QTest::newRow("que des points") << "..." << "fichier";
        QTest::newRow("accents") << "Été à la plage.jpg" << "Été à la plage.jpg";
    }

    void sanitizeName()
    {
        QFETCH(QString, name);
        QFETCH(QString, expected);
        QCOMPARE(Files::sanitizeName(name), expected);
    }

    void contradictorySheets()
    {
        // Même empreinte, morceaux différents : on passe de l'une à l'autre sans perdre ce qu'elles ont en commun
        QTemporaryDir dir;
        Files::FileStore sender(dir.filePath("a")), receiver(dir.filePath("b"), QByteArray(32, 'k'));
        QFile f(dir.filePath("x.bin"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QByteArray(Files::ChunkBytes, '1') + QByteArray(Files::ChunkBytes, '2') + "fin");
        f.close();
        const auto real = sender.import(f.fileName());
        QVERIFY(real);
        using Result = Files::FileStore::ChunkResult;
        const QString id = real->id();
        const QByteArray fake(Files::ChunkBytes, 'x');
        Files::FileInfo liar = *real;
        liar.size = 3 * qint64(Files::ChunkBytes); // plus long, et un faux morceau au milieu
        liar.chunkHashes[1] = liar.chunkHashes[2] = QCryptographicHash::hash(fake, QCryptographicHash::Sha256);
        QVERIFY(receiver.begin(liar));
        QCOMPARE(receiver.writeChunk(id, 0, sender.readChunk(id, 0)), Result::Accepted);
        QCOMPARE(receiver.writeChunk(id, 2, fake), Result::Accepted);
        QCOMPARE(receiver.writeChunk(id, 1, sender.readChunk(id, 1)), Result::Rejected);
        QVERIFY(receiver.changeSheet(*real));
        QCOMPARE(receiver.received(id).count(true), 1); // le premier, commun
        QCOMPARE(receiver.writeChunk(id, 1, sender.readChunk(id, 1)), Result::Accepted);
        QCOMPARE(receiver.writeChunk(id, 2, sender.readChunk(id, 2)), Result::Completed);
        QVERIFY(receiver.exportTo(id, dir.filePath("y.bin")));
        QVERIFY(!receiver.changeSheet(liar)); // entier : plus rien à changer
        receiver.remove(id);
        // La fausse, suivie jusqu'au bout, se dément elle-même
        QVERIFY(receiver.begin(liar));
        QCOMPARE(receiver.writeChunk(id, 0, sender.readChunk(id, 0)), Result::Accepted);
        QCOMPARE(receiver.writeChunk(id, 1, fake), Result::Accepted);
        QCOMPARE(receiver.writeChunk(id, 2, fake), Result::FalseSheet);
        QVERIFY(!receiver.has(id) && receiver.received(id).isEmpty());
    }

    void longNameKeepsExtension()
    {
        const QString n = Files::sanitizeName(QString(300, 'a') + ".tar.gz");
        QVERIFY(n.size() <= 120);
        QVERIFY(n.endsWith(".gz"));
    }

    void riskyFiles()
    {
        for (const char *name : {"setup.exe", "install.SH", "script.ps1", "app.AppImage", "lien.lnk", "x.desktop",
                                 "raccourci.url", "disque.iso", "aide.chm", "a.terminal", "b.webloc", "macro.docm",
                                 "page.html", "dessin.svg", "sans-extension", "piège.pdf.exe"})
            QVERIFY2(Files::isRisky(name), name);
        for (const char *name : {"photo.JPG", "doc.pdf", "notes.txt", "archive.zip", "film.mp4", "rapport.docx"})
            QVERIFY2(!Files::isRisky(name), name);
    }

    void cleanupRemovesOldFiles()
    {
        FileStore store(newStoreDir(), key());
        // Les noms sur le disque ne disent pas l'empreinte (magasin chiffré) : repérés par ce qui apparaît
        const FileInfo old = *store.import(source("vieux.txt", randomBytes(100)));
        const QStringList oldFiles = filesIn(store);
        const FileInfo recent = *store.import(source("recent.txt", randomBytes(100)));
        FileStore author(newStoreDir(), key());
        const FileInfo partial = *author.import(source("partiel.bin", randomBytes(2 * ChunkBytes)));
        const QStringList before = filesIn(store);
        QVERIFY(store.begin(partial));
        QCOMPARE(store.writeChunk(partial.id(), 0, author.readChunk(partial.id(), 0)),
                 FileStore::ChunkResult::Accepted);
        QStringList partialFiles = filesIn(store);
        for (const QString &name : before)
            partialFiles.removeAll(name);
        QCOMPARE(oldFiles.size(), 2);
        QCOMPARE(partialFiles.size(), 2);

        const qint64 day = 24LL * 3600 * 1000;
        for (const QString &name : oldFiles)
            age(store.dir() + "/" + name, 31 * day);
        for (const QString &name : partialFiles)
            age(store.dir() + "/" + name, 40 * day);
        QCOMPARE(store.cleanup(QDateTime::currentMSecsSinceEpoch()), 2);
        QVERIFY(!store.has(old.id()));
        QVERIFY(store.received(partial.id()).isEmpty()); // téléchargement abandonné, effacé aussi
        QVERIFY(store.has(recent.id()));

        store.clear();
        QVERIFY(QDir(store.dir()).entryList(QDir::Files).isEmpty());
    }

    void invalidIdsAreHarmless()
    {
        FileStore store(newStoreDir(), key());
        QVERIFY(!store.has("../etc/passwd"));
        QVERIFY(!store.exportTo("..", m_dir.filePath("x")));
        QVERIFY(store.readChunk("../../x", 0).isEmpty());
        store.remove("../sources/a.txt"); // aucun effet hors du magasin
        QCOMPARE(store.writeChunk(QString(64, 'z'), 0, "x"), FileStore::ChunkResult::Unknown);
    }

    void sealedStoreHidesContentAndNames()
    {
        if (key().isEmpty())
            QSKIP("magasin chiffré seulement");
        FileStore store(newStoreDir(), key());
        const QByteArray marker = "TEXTE-REPERABLE-" + randomBytes(16).toHex();
        const QByteArray content = marker + randomBytes(ChunkBytes) + marker;
        const FileInfo info = *store.import(source("secret.txt", content));
        FileStore author(newStoreDir(), key());
        QVERIFY(store.begin(*author.import(source("partiel.bin", marker + randomBytes(2 * ChunkBytes)))));
        for (const QString &name : filesIn(store)) {
            QVERIFY2(!name.contains(info.id().left(16)), qPrintable(name)); // ni l'empreinte…
            QFile f(store.dir() + "/" + name);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QByteArray raw = f.readAll();
            QVERIFY2(!raw.contains(marker) && !raw.contains("secret.txt"), qPrintable(name)); // …ni le contenu
        }
        QCOMPARE(contentOf(store, info.id()), content);
        // Sans la clé, ou avec une autre : rien de lisible
        FileStore other(store.dir(), QByteArray(32, 'x'));
        QVERIFY(!other.has(info.id()));
        QVERIFY(other.complete().isEmpty());
        FileStore plain(store.dir());
        QVERIFY(plain.complete().isEmpty());
        QVERIFY(plain.readChunk(info.id(), 0).isEmpty());
    }

    void tamperedSealedChunkIsRefused()
    {
        if (key().isEmpty())
            QSKIP("magasin chiffré seulement");
        FileStore store(newStoreDir(), key());
        const FileInfo info = *store.import(source("a.bin", randomBytes(2 * ChunkBytes)));
        QStringList names = filesIn(store).filter(QRegularExpression("^[0-9a-f]{32}$"));
        QCOMPARE(names.size(), 1);
        {
            QFile f(store.dir() + "/" + names.first());
            QVERIFY(f.open(QIODevice::ReadWrite) && f.seek(100));
            QByteArray byte = f.read(1); // un bit inversé : un octet fixe serait, une fois sur 256, déjà celui-là
            QCOMPARE(byte.size(), 1);
            byte[0] = char(byte[0] ^ 1);
            QVERIFY(f.seek(100) && f.write(byte) == 1);
        }
        QVERIFY(store.readChunk(info.id(), 0).isEmpty()); // jamais servi aux autres
        QVERIFY(!store.readChunk(info.id(), 1).isEmpty());
        QVERIFY(!store.exportTo(info.id(), m_dir.filePath("abime")));
    }

    void legacyFilesStayReadableThenGetSealed()
    {
        if (key().isEmpty())
            QSKIP("magasin chiffré seulement");
        const QString dir = newStoreDir();
        const QByteArray content = randomBytes(2 * ChunkBytes + 7);
        QString id, removedId;
        {
            FileStore before(dir); // d'avant le coffre
            id = before.import(source("ancien.bin", content))->id();
            removedId = before.import(source("efface.bin", randomBytes(50)))->id();
        }
        const qint64 oldDate = QFileInfo(dir + "/" + id).lastModified().toMSecsSinceEpoch();
        FileStore store(dir, key());
        QStringList legacy = store.legacyFiles();
        legacy.sort();
        QStringList expected{id, removedId};
        expected.sort();
        QCOMPARE(legacy, expected);
        // Encore en clair, mais lisible et servi aux autres
        QVERIFY(store.has(id));
        QCOMPARE(store.readChunk(id, 2), content.mid(2 * ChunkBytes));
        QCOMPARE(contentOf(store, id), content);

        const FileStore::SealJob job = store.sealJob(id);
        QCOMPARE(job.id, id);
        const QString sealedPath = FileStore::runSealJob(job);
        QVERIFY(!sealedPath.isEmpty());
        QVERIFY(store.commitSealJob(job, sealedPath));
        QVERIFY(!QFile::exists(dir + "/" + id));
        QVERIFY(!QFile::exists(dir + "/" + id + ".json"));
        QCOMPARE(store.legacyFiles(), QStringList({removedId}));
        QVERIFY(store.has(id));
        QVERIFY(store.complete().contains(id));
        QCOMPARE(contentOf(store, id), content);
        QVERIFY(store.sealJob(id).id.isEmpty()); // plus rien à faire
        // La durée de conservation ne repart pas de zéro
        for (const QString &name : filesIn(store).filter(QRegularExpression("^[0-9a-f]{32}")))
            QVERIFY(qAbs(QFileInfo(dir + "/" + name).lastModified().toMSecsSinceEpoch() - oldDate) < 2000);

        // Effacé pendant le chiffrement : rien n'est mis en place
        const FileStore::SealJob late = store.sealJob(removedId);
        const QString latePath = FileStore::runSealJob(late);
        store.remove(removedId);
        QVERIFY(!store.commitSealJob(late, latePath));
        QVERIFY(!QFile::exists(latePath));
        QVERIFY(store.legacyFiles().isEmpty());
        QCOMPARE(store.complete(), QStringList({id}));
    }

    // Copies en clair des fichiers ouverts, paquets partagés, dossier de tor : un dossier à nous seuls, sinon refusé
    void privateDirsAreOurs()
    {
        QTemporaryDir tmp;
        const QString dir = tmp.filePath("a/b");
        QVERIFY(Files::makePrivateDir(dir)); // créé, parents compris
        QVERIFY(QFileInfo(dir).isDir());
        QVERIFY(Files::makePrivateDir(dir)); // déjà là
#ifdef Q_OS_UNIX
        const auto others = QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther
                            | QFile::WriteOther | QFile::ExeOther;
        QVERIFY(!(QFileInfo(dir).permissions() & others));
        QVERIFY(QFile::setPermissions(dir, QFile::permissions(dir) | QFile::ReadOther | QFile::WriteOther));
        QVERIFY(Files::makePrivateDir(dir)); // droits réduits de nouveau
        QVERIFY(!(QFileInfo(dir).permissions() & others));
        // Un lien vers un dossier (préparé par un autre pour nous faire écrire ailleurs) : refusé
        const QString link = tmp.filePath("lien");
        QVERIFY(QFile::link(dir, link));
        QVERIFY(!Files::makePrivateDir(link));
#endif
        // Un fichier à la place du dossier : refusé
        const QString file = tmp.filePath("fichier");
        QFile f(file);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.close();
        QVERIFY(!Files::makePrivateDir(file));

        Files::markFromInternet(file); // sans effet visible ici (Linux) ; ne doit rien casser
        QVERIFY(QFileInfo::exists(file));
    }
};

QTEST_GUILESS_MAIN(TestFileStore)
#include "tst_filestore.moc"
