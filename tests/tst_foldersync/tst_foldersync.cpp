#include "crypto.h"
#include "folderfiles.h"
#include "folderpull.h"
#include "folderindex.h"
#include "protocol.h"
#include "syncengine.h"
#include "syncpath.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include <memory>

using namespace FolderSync;

// Synchronisation de dossiers : ce que les postes s'échangent (offres, index, listes d'empreintes, morceaux), sur un
// faux réseau, et ce qu'un poste hostile ne peut pas obtenir ni faire accepter ; puis ce qui est appliqué sur le
// disque (fichiers récupérés, suppressions, conflits, versions gardées)
namespace {

struct Net;

struct FakeTransport : Transport
{
    Net *net = nullptr;
    QString me;
    QSet<QString> introducible; // cf. mayIntroduce
    Engine *engine = nullptr;

    QString ownDevice() const override { return me; }
    void send(const QString &device, const QJsonObject &message) override;
    void sendBinary(const QString &device, quint8 type, const QByteArray &payload) override;
    qint64 pendingBytes(const QString &) const override { return 0; }
    bool mayIntroduce(const QString &device) const override { return introducible.contains(device); }
};

// Messages livrés plus tard (comme un vrai réseau), seulement entre postes reliés ; tout est compté
struct Net : QObject
{
    QHash<QString, FakeTransport *> nodes;
    QSet<QString> links; // "A>B" et "B>A"
    QHash<QString, int> sent;    // type -> nombre
    QHash<QString, int> largest; // type -> plus grande taille, en JSON
    QList<QJsonObject> indexBatches; // envoyés par A
    std::function<void(const QString &from, const QString &to, QJsonObject &message)> tamper;

    void link(const QString &a, const QString &b)
    {
        links << a + ">" + b << b + ">" + a;
        nodes.value(a)->engine->onConnected(b);
        nodes.value(b)->engine->onConnected(a);
    }
    void cut(const QString &a, const QString &b)
    {
        links.remove(a + ">" + b);
        links.remove(b + ">" + a);
        nodes.value(a)->engine->onDisconnected(b);
        nodes.value(b)->engine->onDisconnected(a);
    }
    void deliver(const QString &from, const QString &to, QJsonObject message)
    {
        if (!links.contains(from + ">" + to))
            return;
        ++sent[message.value("t").toString()];
        int &size = largest[message.value("t").toString()];
        size = qMax(size, int(QJsonDocument(message).toJson(QJsonDocument::Compact).size()));
        if (message.value("t").toString() == "self-fs-index" && from == "A")
            indexBatches << message; // ceux de A seulement : B annonce aussi ce qu'il récupère
        if (tamper)
            tamper(from, to, message);
        QTimer::singleShot(0, this, [this, from, to, message] {
            if (links.contains(from + ">" + to) && nodes.contains(to))
                nodes.value(to)->engine->onMessage(from, message);
        });
    }
    void deliverBinary(const QString &from, const QString &to, quint8 type, const QByteArray &payload)
    {
        if (!links.contains(from + ">" + to))
            return;
        ++sent[QStringLiteral("binary-%1").arg(type)];
        QTimer::singleShot(0, this, [this, from, to, type, payload] {
            if (links.contains(from + ">" + to) && nodes.contains(to))
                nodes.value(to)->engine->onBinary(from, type, payload);
        });
    }
};

void FakeTransport::send(const QString &device, const QJsonObject &message)
{
    net->deliver(me, device, message);
}

void FakeTransport::sendBinary(const QString &device, quint8 type, const QByteArray &payload)
{
    net->deliverBinary(me, device, type, payload);
}

struct Device
{
    QTemporaryDir dir;
    FakeTransport transport;
    std::unique_ptr<Engine> engine;
    QByteArray key = Crypto::randomBytes(32);

    QString data() const { return dir.filePath("donnees"); }
    QString folder(const QString &name = "partage") const { return dir.filePath(name); }
    void start() // (re)démarrage : tout est relu
    {
        engine.reset();
        engine = std::make_unique<Engine>(data(), key, transport);
        transport.engine = engine.get();
    }
};

QByteArray be32(quint32 v)
{
    QByteArray out(4, '\0');
    qToBigEndian(v, out.data());
    return out;
}

} // namespace

class TestFolderSync : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<Net> m_net;
    std::map<QString, std::unique_ptr<Device>> m_devices;

    Device &device(const QString &name)
    {
        auto &d = m_devices[name];
        if (!d) {
            d = std::make_unique<Device>();
            d->transport.net = m_net.get();
            d->transport.me = name;
            m_net->nodes.insert(name, &d->transport);
            d->start();
        }
        return *d;
    }

    static void write(const QString &path, const QByteArray &content)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(content);
    }

    static void touch(const QString &path, qint64 ms)
    {
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.setFileTime(QDateTime::fromMSecsSinceEpoch(ms), QFileDevice::FileModificationTime));
    }

    // Les fichiers du dossier (chemin -> contenu), sans ceux de P2P Chat
    static QMap<QString, QByteArray> contents(const QString &root)
    {
        QMap<QString, QByteArray> out;
        QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString full = it.next();
            const QString rel = QDir(root).relativeFilePath(full);
            QFile f(full);
            if (!isInternal(rel) && f.open(QIODevice::ReadOnly))
                out.insert(rel, f.readAll());
        }
        return out;
    }

    // Les versions gardées (chemin dans .p2pchat-versions -> contenu)
    static QMap<QString, QByteArray> kept(const QString &root)
    {
        QMap<QString, QByteArray> out;
        const QString dir = QDir(root).filePath(VersionsDirName);
        QDirIterator it(dir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString full = it.next();
            QFile f(full);
            if (f.open(QIODevice::ReadOnly))
                out.insert(QDir(dir).relativeFilePath(full), f.readAll());
        }
        return out;
    }

    static QString in(const Device &d, const QString &path) { return QDir(d.folder()).filePath(path); }

    // B a tout ce qu'a A, et A le sait (l'index de B annoncé) : plus rien ne bouge
    bool synced(const QString &id)
    {
        Device &a = device("A"), &b = device("B");
        return QTest::qWaitFor([&] {
            const Index *seen = a.engine->remoteIndex(id, "B");
            return contents(a.folder()) == contents(b.folder()) && seen &&
                   seen->size() == a.engine->localIndex(id)->size() && !b.engine->pullState(id).active &&
                   !a.engine->pullState(id).active;
        }, 5000);
    }

    static FileEntry entry(const QString &path, const QByteArray &content, const Version &v, qint64 modifiedMs,
                           quint64 sequence, bool deleted = false)
    {
        FileEntry e;
        e.path = path;
        e.version = v;
        e.sequence = sequence;
        e.deleted = deleted;
        if (!deleted) {
            e.size = content.size();
            e.modifiedMs = modifiedMs;
            if (!content.isEmpty())
                e.blocks << QCryptographicHash::hash(content, QCryptographicHash::Sha256);
            e.blocksHash = FileEntry::hashOf(e.blocks);
        }
        return e;
    }

    static Version version(const QMap<QString, quint64> &counters)
    {
        QJsonObject o;
        for (auto it = counters.cbegin(); it != counters.cend(); ++it)
            o.insert(it.key(), QString::number(it.value()));
        return *Version::fromJson(o);
    }

    // A partage un dossier avec B, qui l'accepte ; rend l'identifiant
    QString shareAToB(const QStringList &files = {"a.txt"})
    {
        Device &a = device("A"), &b = device("B");
        for (const QString &f : files)
            write(QDir(a.folder()).filePath(f), f.toUtf8());
        const QString id = a.engine->addFolder(a.folder(), "Documents", FolderType::SendReceive, {"B"});
        if (id.isEmpty())
            return {};
        m_net->link("A", "B");
        if (!QTest::qWaitFor([&] { return b.engine->offers().size() == 1; }, 5000))
            return {};
        if (!b.engine->acceptOffer("A", id, b.folder(), FolderType::SendReceive))
            return {};
        static_cast<void>(QTest::qWaitFor([&] {
            const Index *r = b.engine->remoteIndex(id, "A");
            return r && r->size() >= files.size();
        }, 5000));
        return id;
    }

    // Demande à un poste ; rend (ok, données)
    static std::pair<bool, QByteArray> block(Engine &e, const QString &device, const QString &id, const QString &path,
                                             int index, const QByteArray &hash)
    {
        std::optional<std::pair<bool, QByteArray>> out;
        e.requestBlock(device, id, path, index, hash, [&](bool ok, const QByteArray &d) { out = {ok, d}; });
        static_cast<void>(QTest::qWaitFor([&] { return out.has_value(); }, 5000));
        return out.value_or(std::pair<bool, QByteArray>{false, "sans réponse"});
    }

    static std::pair<bool, QList<QByteArray>> hashes(Engine &e, const QString &device, const QString &id,
                                                     const FileEntry &entry)
    {
        std::optional<std::pair<bool, QList<QByteArray>>> out;
        e.requestHashes(device, id, entry.path, entry.blocksHash, FileEntry::blockCount(entry.size),
                        [&](bool ok, const QList<QByteArray> &h) { out = {ok, h}; });
        static_cast<void>(QTest::qWaitFor([&] { return out.has_value(); }, 5000));
        return out.value_or(std::pair<bool, QList<QByteArray>>{false, {}});
    }

private slots:
    void init()
    {
        m_devices.clear();
        m_net = std::make_unique<Net>();
    }

    void cleanup()
    {
        m_devices.clear();
        m_net.reset();
    }

    void offerIsAcceptedAndIndexArrives()
    {
        Device &a = device("A"), &b = device("B");
        write(QDir(a.folder()).filePath("notes.txt"), "bonjour");
        write(QDir(a.folder()).filePath("photos/vacances.jpg"), QByteArray(BlockBytes + 10, 'p'));
        const QString id = a.engine->addFolder(a.folder(), "Documents", FolderType::SendReceive, {"B"});
        QVERIFY(!id.isEmpty());
        QCOMPARE(a.engine->localIndex(id)->size(), 2);
        QVERIFY(QFileInfo::exists(QDir(a.folder()).filePath(MarkerName)));

        m_net->link("A", "B");
        QTRY_COMPARE(b.engine->offers().size(), 1);
        const Offer offer = b.engine->offers().constFirst();
        QCOMPARE(offer.device, QString("A"));
        QCOMPARE(offer.folderId, id);
        QCOMPARE(offer.label, QString("Documents"));
        QCOMPARE(m_net->sent.value("self-fs-index"), 0); // rien avant d'avoir accepté

        QVERIFY(b.engine->acceptOffer("A", id, b.folder(), FolderType::SendReceive));
        QVERIFY(b.engine->offers().isEmpty());
        QCOMPARE(b.engine->folder(id)->label, QString("Documents"));
        QTRY_COMPARE(b.engine->remoteIndex(id, "A") ? b.engine->remoteIndex(id, "A")->size() : 0, 2);
        const FileEntry *e = b.engine->remoteIndex(id, "A")->entry("photos/vacances.jpg");
        QCOMPARE(e->size, qint64(BlockBytes + 10));
        QCOMPARE(e->blocksHash, a.engine->localIndex(id)->entry("photos/vacances.jpg")->blocksHash);
        QVERIFY(e->blocks.isEmpty()); // la liste vient à la demande
        QCOMPARE(e->version, a.engine->localIndex(id)->entry("photos/vacances.jpg")->version);
        // Le dossier de B est vide : A le sait (rien à annoncer)
        QTRY_VERIFY(a.engine->remoteIndex(id, "B"));
        QCOMPARE(a.engine->remoteIndex(id, "B")->size(), 0);
    }

    void onlyChangesAreSentAgain()
    {
        const QString id = shareAToB({"a.txt", "b.txt"});
        QVERIFY(!id.isEmpty());
        Device &a = device("A"), &b = device("B");
        // Un ajout : seule la nouvelle entrée part
        m_net->indexBatches.clear();
        write(QDir(a.folder()).filePath("c.txt"), "trois");
        a.engine->rescan(id);
        QTRY_COMPARE(b.engine->remoteIndex(id, "A")->size(), 3);
        QCOMPARE(m_net->indexBatches.size(), 1);
        QCOMPARE(m_net->indexBatches.constFirst().value("x").toArray().size(), 1);

        // Reconnectés, puis redémarrés : B dit ce qu'il connaît déjà, rien n'est renvoyé
        m_net->cut("A", "B");
        b.start();
        QCOMPARE(b.engine->remoteIndex(id, "A")->size(), 3); // relu du disque
        m_net->indexBatches.clear();
        m_net->sent.clear();
        m_net->link("A", "B");
        QTRY_VERIFY(m_net->sent.value("self-fs-hello") >= 2);
        QTest::qWait(50);
        QVERIFY(m_net->indexBatches.isEmpty());

        // L'index de A recréé (perdu) : nouvelle époque, B reprend tout
        m_net->cut("A", "B");
        QVERIFY(QFile::remove(QDir(a.data()).filePath(id + "/local.idx")));
        a.start();
        a.engine->rescan(id);
        m_net->link("A", "B");
        QTRY_COMPARE(b.engine->remoteIndex(id, "A")->epoch(), a.engine->localIndex(id)->epoch());
        QTRY_COMPARE(b.engine->remoteIndex(id, "A")->size(), 3);
    }

    void largeIndexGoesInBatches()
    {
        Device &a = device("A");
        QStringList files;
        for (int i = 0; i < 1200; ++i)
            files << QStringLiteral("dossier-%1/fichier-avec-un-nom-assez-long-%2.txt").arg(i % 7).arg(i);
        const QString id = shareAToB(files);
        QVERIFY(!id.isEmpty());
        QTRY_COMPARE(device("B").engine->remoteIndex(id, "A")->size(), 1200);
        QVERIFY(m_net->indexBatches.size() >= 3);
        for (const QJsonObject &batch : std::as_const(m_net->indexBatches)) {
            QVERIFY(batch.value("x").toArray().size() <= MaxEntriesPerBatch);
            QVERIFY(QJsonDocument(batch).toJson(QJsonDocument::Compact).size() < 200 * 1024);
        }
        Q_UNUSED(a)
    }

    void hashesAndBlocksAreFetched()
    {
        Device &a = device("A"), &b = device("B");
        QByteArray content;
        for (int i = 0; i < 5; ++i)
            content += QByteArray(BlockBytes, char('a' + i));
        content += "fin";
        write(QDir(a.folder()).filePath("grand.bin"), content);
        const QString id = shareAToB({"petit.txt"});
        QVERIFY(!id.isEmpty());
        b.engine->setPaused(id, true); // B ne récupère rien de lui-même : seules les demandes d'ici comptent
        a.engine->rescan(id);
        QTRY_VERIFY(b.engine->remoteIndex(id, "A")->entry("grand.bin"));
        const FileEntry entry = *b.engine->remoteIndex(id, "A")->entry("grand.bin");

        // La liste, en plusieurs trames (2 empreintes par trame ici), vérifiée avec son empreinte
        a.engine->setHashesPerFrame(2);
        const QString frames = QStringLiteral("binary-%1").arg(Protocol::FolderHashesFrame);
        const int before = m_net->sent.value(frames);
        const auto [ok, list] = hashes(*b.engine, "A", id, entry);
        QVERIFY(ok);
        QCOMPARE(list, a.engine->localIndex(id)->entry("grand.bin")->blocks);
        QCOMPARE(m_net->sent.value(frames) - before, 3);

        // Chaque morceau
        QByteArray rebuilt;
        for (int i = 0; i < list.size(); ++i) {
            const auto [okBlock, data] = block(*b.engine, "A", id, "grand.bin", i, list.at(i));
            QVERIFY(okBlock);
            rebuilt += data;
        }
        QCOMPARE(rebuilt, content);

        // Fichier vide : rien à demander
        const FileEntry *empty = nullptr;
        write(QDir(a.folder()).filePath("vide.txt"), {});
        a.engine->rescan(id);
        QTRY_VERIFY((empty = b.engine->remoteIndex(id, "A")->entry("vide.txt")));
        QVERIFY(hashes(*b.engine, "A", id, *empty).first);
    }

    void requestsAreRefused()
    {
        Device &a = device("A"), &b = device("B");
        write(QDir(a.folder()).filePath("secret/x.txt"), "x");
        const QString id = shareAToB({"a.txt"});
        QVERIFY(!id.isEmpty());
        a.engine->rescan(id);
        QTRY_VERIFY(b.engine->remoteIndex(id, "A")->entry("secret/x.txt"));
        const QByteArray hashA = QCryptographicHash::hash("a.txt", QCryptographicHash::Sha256);

        QVERIFY(block(*b.engine, "A", id, "a.txt", 0, hashA).first);
        // Mauvaise empreinte, rang hors du fichier, chemin qui remonte, fichier inconnu, autre dossier
        QVERIFY(!block(*b.engine, "A", id, "a.txt", 0, QByteArray(32, 'x')).first);
        QVERIFY(!block(*b.engine, "A", id, "a.txt", 1, hashA).first);
        QVERIFY(!block(*b.engine, "A", id, "../a.txt", 0, hashA).first);
        QVERIFY(!block(*b.engine, "A", id, "inconnu.txt", 0, hashA).first);
        QVERIFY(!block(*b.engine, "A", Index::newFolderId(), "a.txt", 0, hashA).first);
        // Liste : autre empreinte de liste
        FileEntry forged = *b.engine->remoteIndex(id, "A")->entry("a.txt");
        forged.blocksHash = QByteArray(32, 'y');
        QVERIFY(!hashes(*b.engine, "A", id, forged).first);

        // Changé sur le disque depuis le parcours : refusé (l'empreinte ne correspond plus)
        write(QDir(a.folder()).filePath("a.txt"), "a.TXT");
        QVERIFY(!block(*b.engine, "A", id, "a.txt", 0, hashA).first);

#ifdef Q_OS_UNIX
        // Un sous-dossier remplacé par un lien vers un autre endroit, qui a le même fichier : refusé
        QTemporaryDir outside;
        write(outside.filePath("x.txt"), "x");
        QVERIFY(QDir(QDir(a.folder()).filePath("secret")).removeRecursively());
        QVERIFY(QFile::link(outside.path(), QDir(a.folder()).filePath("secret")));
        QVERIFY(!block(*b.engine, "A", id, "secret/x.txt", 0, QCryptographicHash::hash("x", QCryptographicHash::Sha256))
                     .first);
#endif
    }

    void strangerGetsNothing()
    {
        // C n'est pas un poste du dossier (et A ne l'accepte pas de lui-même) : il ne voit qu'une offre s'il l'annonce
        const QString id = shareAToB({"a.txt"});
        QVERIFY(!id.isEmpty());
        Device &a = device("A"), &c = device("C");
        m_net->link("A", "C");
        QTest::qWait(50);
        QVERIFY(c.engine->offers().isEmpty()); // A ne lui propose rien
        // C se fait passer pour un poste du dossier : il l'annonce, puis demande un morceau
        m_net->deliver("C", "A", {{"t", "self-fs-hello"},
                                  {"f", QJsonArray{QJsonObject{{"id", id},
                                                               {"n", "x"},
                                                               {"e", QString(16, '1')},
                                                               {"k", "0"},
                                                               {"ke", QString(16, '0')},
                                                               {"ds", QJsonArray{"B"}}}}}});
        QTest::qWait(50);
        QVERIFY(!a.engine->folder(id)->devices.contains("C"));
        const QByteArray hashA = QCryptographicHash::hash("a.txt", QCryptographicHash::Sha256);
        // C est relié à A, mais le dossier n'est pas partagé avec lui : A refuse
        std::optional<bool> ok;
        c.engine->requestBlock("A", id, "a.txt", 0, hashA, [&](bool r, const QByteArray &) { ok = r; });
        QTRY_VERIFY(ok.has_value());
        QVERIFY(!*ok);
        QVERIFY(!a.engine->remoteIndex(id, "C"));
        // Un index envoyé par C n'est pas pris
        m_net->deliver("C", "A", {{"t", "self-fs-index"}, {"f", id}, {"e", QString(16, '1')}, {"x", QJsonArray{}}});
        QTest::qWait(20);
        QVERIFY(!a.engine->remoteIndex(id, "C"));
    }

    void devicesAreIntroduced()
    {
        // A partage avec B et C ; B et C, nos postes, se découvrent par A et s'échangent leurs index
        Device &a = device("A"), &b = device("B"), &c = device("C");
        b.transport.introducible = {"C"};
        c.transport.introducible = {"B"};
        write(QDir(a.folder()).filePath("a.txt"), "a");
        const QString id = a.engine->addFolder(a.folder(), "Partagé", FolderType::SendReceive, {"B", "C"});
        m_net->link("A", "B");
        m_net->link("A", "C");
        QTRY_COMPARE(b.engine->offers().size(), 1);
        QTRY_COMPARE(c.engine->offers().size(), 1);
        write(QDir(b.folder()).filePath("b.txt"), "b");
        QVERIFY(b.engine->acceptOffer("A", id, b.folder(), FolderType::SendReceive));
        QVERIFY(c.engine->acceptOffer("A", id, c.folder(), FolderType::SendReceive));
        QTRY_VERIFY(b.engine->folder(id)->devices.contains("C"));
        QTRY_VERIFY(c.engine->folder(id)->devices.contains("B"));
        m_net->link("B", "C");
        QTRY_VERIFY(c.engine->remoteIndex(id, "B") && c.engine->remoteIndex(id, "B")->entry("b.txt"));
        // Sans présentation acceptée (A, ici), pas de partage de lui-même
        QVERIFY(!a.engine->folder(id)->devices.contains("D"));
    }

    void receiveOnlyAnnouncesNoLocalChange()
    {
        Device &a = device("A"), &b = device("B");
        write(QDir(a.folder()).filePath("a.txt"), "a");
        const QString id = a.engine->addFolder(a.folder(), "Sauvegarde", FolderType::SendReceive, {"B"});
        m_net->link("A", "B");
        QTRY_COMPARE(b.engine->offers().size(), 1);
        write(QDir(b.folder()).filePath("ajout-local.txt"), "local");
        QVERIFY(b.engine->acceptOffer("A", id, b.folder(), FolderType::ReceiveOnly));
        QTRY_VERIFY(b.engine->localIndex(id)->entry("a.txt")); // reçu : annoncé
        QCOMPARE(b.engine->localIndex(id)->size(), 1);
        QVERIFY(b.engine->lastScan(id)->changed.size() >= 1); // vu, signalé, mais pas annoncé
        QTRY_VERIFY(a.engine->remoteIndex(id, "B") && a.engine->remoteIndex(id, "B")->entry("a.txt"));
        QCOMPARE(a.engine->remoteIndex(id, "B")->size(), 1);
    }

    void forgedAnswersAreRejected()
    {
        Device &a = device("A"), &b = device("B");
        write(QDir(a.folder()).filePath("x.bin"), QByteArray(3 * BlockBytes, 'x'));
        const QString id = shareAToB({"a.txt"});
        QVERIFY(!id.isEmpty());
        a.engine->rescan(id);
        QTRY_VERIFY(b.engine->remoteIndex(id, "A")->entry("x.bin"));
        const FileEntry entry = *b.engine->remoteIndex(id, "A")->entry("x.bin");
        const QByteArray hashX = a.engine->localIndex(id)->entry("x.bin")->blocks.at(0);

        // Des données qui ne correspondent pas à l'empreinte demandée : refusées
        m_net->tamper = [](const QString &, const QString &, QJsonObject &m) {
            if (m.value("t").toString() == "self-fs-breq")
                m.insert("t", "perdu"); // A ne la reçoit pas : c'est nous qui répondons à sa place
        };
        std::optional<std::pair<bool, QByteArray>> out;
        b.engine->requestBlock("A", id, "x.bin", 0, hashX, [&](bool ok, const QByteArray &d) { out = {ok, d}; });
        // Numéro de la demande : le premier de B
        b.engine->onBinary("C", Protocol::FolderBlockFrame, be32(1) + QByteArray(BlockBytes, 'x')); // pas à C
        QVERIFY(!out.has_value());
        b.engine->onBinary("A", Protocol::FolderBlockFrame, be32(1) + QByteArray(BlockBytes, 'y'));
        QTRY_VERIFY(out.has_value());
        QVERIFY(!out->first);
        QVERIFY(out->second.isEmpty());

        // Liste : un total différent de celui demandé, puis une liste qui ne correspond pas à son empreinte
        std::optional<bool> listOk;
        m_net->tamper = [](const QString &, const QString &, QJsonObject &m) {
            if (m.value("t").toString() == "self-fs-hreq")
                m.insert("t", "perdu");
        };
        b.engine->requestHashes("A", id, "x.bin", entry.blocksHash, 3, [&](bool ok, const QList<QByteArray> &) { listOk = ok; });
        b.engine->onBinary("A", Protocol::FolderHashesFrame, be32(2) + be32(0) + be32(4) + QByteArray(32, 'h'));
        QTRY_VERIFY(listOk.has_value());
        QVERIFY(!*listOk);
        listOk.reset();
        b.engine->requestHashes("A", id, "x.bin", entry.blocksHash, 3, [&](bool ok, const QList<QByteArray> &) { listOk = ok; });
        b.engine->onBinary("A", Protocol::FolderHashesFrame, be32(3) + be32(0) + be32(3) + QByteArray(96, 'h'));
        QTRY_VERIFY(listOk.has_value());
        QVERIFY(!*listOk);

        // Coupé : les demandes en cours échouent
        listOk.reset();
        b.engine->requestHashes("A", id, "x.bin", entry.blocksHash, 3, [&](bool ok, const QList<QByteArray> &) { listOk = ok; });
        m_net->cut("A", "B");
        QVERIFY(listOk.has_value());
        QVERIFY(!*listOk);
    }

    void hostileIndexEntriesAreSkipped()
    {
        Device &b = device("B");
        const QString id = shareAToB({"a.txt"});
        QVERIFY(!id.isEmpty());
        const QString epoch = b.engine->remoteIndex(id, "A")->epoch();
        const QJsonObject good = b.engine->remoteIndex(id, "A")->entry("a.txt")->toJson(false);
        QJsonObject climbing = good, wrongCount = good, own = good;
        climbing.insert("p", "../../.bashrc");
        climbing.insert("q", "50");
        wrongCount.insert("p", "liste.txt");
        wrongCount.insert("b", QJsonArray{"AAAA"});
        wrongCount.insert("q", "51");
        own.insert("p", ".p2pchat-folder");
        own.insert("q", "52");
        QJsonObject fine = good;
        fine.insert("p", "nouveau.txt");
        fine.insert("q", "53");
        m_net->deliver("A", "B", {{"t", "self-fs-index"}, {"f", id}, {"e", epoch},
                                  {"x", QJsonArray{climbing, wrongCount, own, fine}}});
        QTRY_VERIFY(b.engine->remoteIndex(id, "A")->entry("nouveau.txt"));
        QCOMPARE(b.engine->remoteIndex(id, "A")->size(), 2);
        // Un lot d'une autre époque, ou trop gros : ignoré
        fine.insert("p", "autre-epoque.txt");
        m_net->deliver("A", "B", {{"t", "self-fs-index"}, {"f", id}, {"e", QString(16, '7')}, {"x", QJsonArray{fine}}});
        QJsonArray many;
        for (int i = 0; i <= MaxEntriesPerBatch; ++i) {
            QJsonObject e = good;
            e.insert("p", QStringLiteral("trop-%1").arg(i));
            e.insert("q", QString::number(100 + i));
            many.append(e);
        }
        m_net->deliver("A", "B", {{"t", "self-fs-index"}, {"f", id}, {"e", epoch}, {"x", many}});
        QTest::qWait(50);
        QCOMPARE(b.engine->remoteIndex(id, "A")->size(), 2);
    }

    void helloFitsInAFrame()
    {
        // Le plus gros hello possible : tous les dossiers, chacun partagé avec le plus de postes (adresses onion)
        Device &a = device("A");
        const QString peer = QString(56, 'p') + ".onion";
        QStringList devices{peer};
        for (int i = 1; i < MaxFolderDevices + 3; ++i)
            devices << QStringLiteral("%1").arg(i, 56, 10, QChar('0')) + ".onion";
        for (int i = 0; i < MaxFolders + 2; ++i)
            a.engine->addFolder(a.folder(QStringLiteral("d%1").arg(i)), QString(MaxLabelLength + 10, 'n'),
                                FolderType::SendReceive, devices);
        QCOMPARE(a.engine->folders().size(), MaxFolders);
        QCOMPARE(a.engine->folders().constFirst().devices.size(), MaxFolderDevices);
        Device &p = device(peer);
        Q_UNUSED(p)
        m_net->link("A", peer);
        QTRY_VERIFY(m_net->largest.value("self-fs-hello") > 0);
        QVERIFY2(m_net->largest.value("self-fs-hello") < 256 * 1024 - 1024,
                 qPrintable(QString::number(m_net->largest.value("self-fs-hello"))));
    }

    // ---------------------------------------------------------------- Étape 3 : appliquer

    void planFollowsVersions()
    {
        const QString id = Index::newFolderId();
        Index local(id, "L"), r(id, "R"), s(id, "S");
        const Version l1 = version({{"L", 10}}), r1 = version({{"L", 10}, {"R", 20}});
        // Plus récent ailleurs : récupéré, d'abord chez le poste de cette version, puis chez ceux qui ont le même
        local.recordReceived(entry("neuf.txt", "v1", l1, 1000, 0));
        r.recordRemote(entry("neuf.txt", "v2", r1, 2000, 1));
        s.recordRemote(entry("neuf.txt", "v2", r1, 2000, 1));
        // Le même partout : rien
        local.recordReceived(entry("egal.txt", "e", l1, 1000, 0));
        r.recordRemote(entry("egal.txt", "e", l1, 1000, 2));
        // Plus ancien ailleurs : rien
        local.recordReceived(entry("ancien.txt", "n", r1, 1000, 0));
        r.recordRemote(entry("ancien.txt", "o", l1, 1000, 3));
        // Conflit perdu (l'autre est plus récent) : récupéré, le nôtre gardé à côté ; gagné : rien
        local.recordReceived(entry("perdu.txt", "ici", version({{"L", 11}}), 1000, 0));
        r.recordRemote(entry("perdu.txt", "là", version({{"R", 21}}), 5000, 4));
        local.recordReceived(entry("gagne.txt", "ici", version({{"L", 11}}), 9000, 0));
        r.recordRemote(entry("gagne.txt", "là", version({{"R", 21}}), 5000, 5));
        // Conflit au même contenu : la version seule
        local.recordReceived(entry("pareil.txt", "x", version({{"L", 11}}), 1000, 0));
        r.recordRemote(entry("pareil.txt", "x", version({{"R", 21}}), 7000, 6));
        // Supprimé ailleurs : mis de côté ; jamais eu ici : rien
        local.recordReceived(entry("parti.txt", "p", l1, 1000, 0));
        r.recordRemote(entry("parti.txt", {}, r1, 0, 7, true));
        r.recordRemote(entry("inconnu.txt", {}, r1, 0, 8, true));
        // Supprimé ici, modifié ailleurs en même temps : la modification gagne, sans copie
        local.recordReceived(entry("garde.txt", {}, version({{"L", 11}}), 0, 0, true));
        r.recordRemote(entry("garde.txt", "g", version({{"R", 21}}), 1000, 9));
        // Inconnu ici
        r.recordRemote(entry("nouveau.txt", "n", r1, 1000, 10));

        const std::map<QString, const Index *> remotes{{"R", &r}, {"S", &s}};
        QHash<QString, Action> byPath;
        for (const Action &a : plan(local, remotes, {"R", "S"}))
            byPath.insert(a.target.path, a);
        QCOMPARE(QSet<QString>(byPath.keyBegin(), byPath.keyEnd()),
                 QSet<QString>({"neuf.txt", "perdu.txt", "pareil.txt", "parti.txt", "garde.txt", "nouveau.txt"}));
        QCOMPARE(byPath["neuf.txt"].kind, Action::Fetch);
        QCOMPARE(byPath["neuf.txt"].sources, QStringList({"R", "S"}));
        QVERIFY(!byPath["neuf.txt"].conflict);
        QCOMPARE(byPath["perdu.txt"].kind, Action::Fetch);
        QVERIFY(byPath["perdu.txt"].conflict);
        QCOMPARE(byPath["perdu.txt"].target.version, version({{"L", 11}, {"R", 21}})); // les deux vues
        QCOMPARE(byPath["pareil.txt"].kind, Action::Adopt);
        QCOMPARE(byPath["pareil.txt"].target.modifiedMs, qint64(1000)); // notre fichier ne change pas
        QCOMPARE(byPath["parti.txt"].kind, Action::Delete);
        QCOMPARE(byPath["garde.txt"].kind, Action::Fetch);
        QVERIFY(!byPath["garde.txt"].conflict);
        QVERIFY(!byPath["nouveau.txt"].base);
        // Sans poste connecté : à faire, mais sans source
        for (const Action &a : plan(local, remotes, {}))
            QVERIFY(a.sources.isEmpty());
        // La règle du conflit est la même vue des deux côtés
        const FileEntry x = entry("c", "1", version({{"L", 1}}), 5, 1), y = entry("c", "2", version({{"R", 1}}), 5, 1);
        QVERIFY(winsConflict(x, y) != winsConflict(y, x));
    }

    void diskHelpers()
    {
        QTemporaryDir d;
        const QString root = d.path();
        const qint64 t = QDateTime(QDate(2026, 12, 18), QTime(14, 30, 0)).toMSecsSinceEpoch();
        // Copies en conflit : la date de la version perdante, et son poste
        QCOMPARE(conflictPath(root, "docs/notes.txt", t, "abcdefghijk.onion"),
                 QString("docs/notes.sync-conflict-20261218-143000-abcdefgh.txt"));
        QCOMPARE(conflictPath(root, ".bashrc", t, "X"), QString(".bashrc.sync-conflict-20261218-143000-x"));
        write(QDir(root).filePath("docs/notes.sync-conflict-20261218-143000-abcdefgh.txt"), "déjà là");
        QCOMPARE(conflictPath(root, "docs/notes.txt", t, "abcdefghijk.onion"),
                 QString("docs/notes.sync-conflict-20261218-143000-abcdefgh-2.txt"));
        const QString longName = conflictPath(root, QString(250, QChar(0xe9)) + ".txt", t, "a");
        QVERIFY(!longName.isEmpty());
        QCOMPARE(checkPath(longName), longName);
        QVERIFY(longName.endsWith(".txt"));

        // Versions gardées, puis effacées au bout de 30 jours
        write(QDir(root).filePath("a/b.txt"), "1");
        QVERIFY(keepVersion(root, "a/b.txt", t));
        QVERIFY(!QFile::exists(QDir(root).filePath("a/b.txt")));
        write(QDir(root).filePath("a/b.txt"), "2");
        QVERIFY(keepVersion(root, "a/b.txt", t));
        QVERIFY(keepVersion(root, "absent.txt", t)); // rien à garder
        const QMap<QString, QByteArray> versions = kept(root);
        QCOMPARE(versions.value("a/b~20261218-143000.txt"), QByteArray("1"));
        QCOMPARE(versions.value("a/b~20261218-143000-2.txt"), QByteArray("2"));
        const qint64 day = 24 * 3600 * 1000LL;
        QCOMPARE(pruneVersions(root, t + 29 * day), 0);
        QCOMPARE(pruneVersions(root, t + 31 * day), 2);
        QVERIFY(!QFileInfo::exists(QDir(root).filePath(QString(VersionsDirName) + "/a")));

        // Dossiers du chemin : créés, jamais au travers d'un lien ni d'un fichier
        QCOMPARE(prepareParent(root, "n/o/p.txt"), QDir(root).filePath("n/o"));
        QVERIFY(QFileInfo(QDir(root).filePath("n/o")).isDir());
        QCOMPARE(prepareParent(root, "racine.txt"), root);
        write(QDir(root).filePath("fichier"), "f");
        QString why;
        QVERIFY(prepareParent(root, "fichier/x.txt", &why).isEmpty());
        QVERIFY(!why.isEmpty());
        // Vides après une suppression : retirés jusqu'à la racine
        removeEmptyParents(root, "n/o/p.txt");
        QVERIFY(!QFileInfo::exists(QDir(root).filePath("n")));
#ifdef Q_OS_UNIX
        QTemporaryDir outside;
        QVERIFY(QFile::link(outside.path(), QDir(root).filePath("lien")));
        QVERIFY(prepareParent(root, "lien/x.txt").isEmpty());
        QVERIFY(prepareParent(root, "lien/sous/x.txt").isEmpty());
        QVERIFY(QDir(outside.path()).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
        // .p2pchat-tmp remplacé par un lien : seul le lien est effacé
        write(outside.filePath("garde.txt"), "g");
        QVERIFY(QFile::link(outside.path(), QDir(root).filePath(TempDirName)));
        clearTemp(root);
        QVERIFY(QFile::exists(outside.filePath("garde.txt")));
        QVERIFY(tempDir(root) != QString() || !QFileInfo(QDir(root).filePath(TempDirName)).isSymLink());
#endif
    }

    void filesArePulled()
    {
        Device &a = device("A"), &b = device("B");
        QByteArray big;
        for (int i = 0; i < 3; ++i)
            big += QByteArray(BlockBytes, char('k' + i));
        big += "reste";
        write(in(a, "photos/grand.bin"), big);
        write(in(a, "vide.txt"), {});
        touch(in(a, "photos/grand.bin"), 1700000000000);
        const QString id = shareAToB({"a.txt", "docs/notes.txt"});
        QVERIFY(!id.isEmpty());
        QVERIFY(synced(id));
        QCOMPARE(contents(b.folder()).size(), 4);
        QCOMPARE(QFileInfo(in(b, "photos/grand.bin")).lastModified().toMSecsSinceEpoch(), qint64(1700000000000));
        // B a les versions de A : plus rien à faire de part et d'autre
        const QList<FileEntry> entries = a.engine->localIndex(id)->entries();
        for (const FileEntry &e : entries)
            QCOMPARE(b.engine->localIndex(id)->entry(e.path)->version, e.version);
        QCOMPARE(b.engine->pullState(id).needed, 0);
        QVERIFY(b.engine->pullState(id).problems.isEmpty());
        QVERIFY(QDir(in(b, TempDirName)).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
        QVERIFY(kept(b.folder()).isEmpty());
        // Redémarré : rien n'est récupéré de nouveau
        m_net->cut("A", "B");
        b.start();
        m_net->sent.clear();
        m_net->link("A", "B");
        QTest::qWait(400);
        QCOMPARE(m_net->sent.value(QStringLiteral("binary-%1").arg(Protocol::FolderBlockFrame)), 0);
    }

    void changesAndDeletionsPropagate()
    {
        const QString id = shareAToB({"a.txt", "sous/dossier/b.txt"});
        QVERIFY(!id.isEmpty());
        Device &a = device("A"), &b = device("B");
        QVERIFY(synced(id));
        // Modifié chez A : l'ancienne version est gardée chez B
        write(in(a, "a.txt"), "a, version 2");
        a.engine->rescan(id);
        QTRY_COMPARE(contents(b.folder()).value("a.txt"), QByteArray("a, version 2"));
        QCOMPARE(kept(b.folder()).size(), 1);
        QVERIFY(kept(b.folder()).firstKey().startsWith("a~"));
        QCOMPARE(kept(b.folder()).first(), QByteArray("a.txt"));
        // Supprimé chez A : mis de côté chez B, et les dossiers devenus vides disparaissent
        QVERIFY(QFile::remove(in(a, "sous/dossier/b.txt")));
        a.engine->rescan(id);
        QTRY_VERIFY(!QFile::exists(in(b, "sous/dossier/b.txt")));
        QVERIFY(!QFileInfo::exists(in(b, "sous")));
        QCOMPARE(kept(b.folder()).size(), 2);
        QVERIFY(b.engine->localIndex(id)->entry("sous/dossier/b.txt")->deleted);
        // Dans l'autre sens
        write(in(b, "a.txt"), "a, version 3, de B");
        b.engine->rescan(id);
        QTRY_COMPARE(contents(a.folder()).value("a.txt"), QByteArray("a, version 3, de B"));
        QVERIFY(synced(id));
    }

    void conflictKeepsBothVersions()
    {
        const QString id = shareAToB({"doc.txt"});
        QVERIFY(!id.isEmpty());
        Device &a = device("A"), &b = device("B");
        QVERIFY(synced(id));
        // Modifié des deux côtés pendant une coupure ; celle de B est la plus récente
        m_net->cut("A", "B");
        const qint64 t = QDateTime::currentMSecsSinceEpoch() / 1000 * 1000;
        write(in(a, "doc.txt"), "version de A");
        touch(in(a, "doc.txt"), t - 60000);
        write(in(b, "doc.txt"), "version de B, plus récente");
        touch(in(b, "doc.txt"), t);
        a.engine->rescan(id);
        b.engine->rescan(id);
        m_net->link("A", "B");
        // Chez A, la version de B prend la place, et celle de A est gardée à côté ; la copie gagne B
        const QString copy = "doc.sync-conflict-" +
                             QDateTime::fromMSecsSinceEpoch(t - 60000).toString("yyyyMMdd-HHmmss") + "-a.txt";
        QTRY_COMPARE(contents(a.folder()).value("doc.txt"), QByteArray("version de B, plus récente"));
        QCOMPARE(contents(a.folder()).value(copy), QByteArray("version de A"));
        QVERIFY(synced(id));
        QCOMPARE(contents(b.folder()).keys(), QStringList({copy, "doc.txt"}));
        // Plus de conflit : la même version des deux côtés, et rien de plus ne bouge
        QTRY_COMPARE(b.engine->localIndex(id)->entry("doc.txt")->version,
                     a.engine->localIndex(id)->entry("doc.txt")->version);
        QTest::qWait(300);
        QCOMPARE(contents(a.folder()).size(), 2);
        QCOMPARE(contents(b.folder()).size(), 2);
        QVERIFY(kept(a.folder()).isEmpty());
        QVERIFY(kept(b.folder()).isEmpty()); // B n'a rien remplacé
    }

    void modificationWinsOverDeletion()
    {
        const QString id = shareAToB({"x.txt"});
        QVERIFY(!id.isEmpty());
        Device &a = device("A"), &b = device("B");
        QVERIFY(synced(id));
        m_net->cut("A", "B");
        QVERIFY(QFile::remove(in(a, "x.txt")));
        a.engine->rescan(id);
        write(in(b, "x.txt"), "modifié chez B");
        b.engine->rescan(id);
        m_net->link("A", "B");
        QTRY_COMPARE(contents(a.folder()).value("x.txt"), QByteArray("modifié chez B"));
        QVERIFY(synced(id));
        QVERIFY(QFile::exists(in(b, "x.txt")));
    }

    void localChangeIsNeverOverwrittenUnseen()
    {
        // B modifie un fichier, pas encore parcouru, quand la version suivante de A arrive : le parcours d'avant la
        // passe le voit, c'est un conflit, et la modification de B est gardée
        const QString id = shareAToB({"x.txt"});
        QVERIFY(!id.isEmpty());
        Device &a = device("A"), &b = device("B");
        QVERIFY(synced(id));
        const qint64 t = QDateTime::currentMSecsSinceEpoch() / 1000 * 1000;
        write(in(b, "x.txt"), "modifié chez B, pas encore vu");
        touch(in(b, "x.txt"), t - 60000);
        write(in(a, "x.txt"), "modifié chez A");
        touch(in(a, "x.txt"), t);
        a.engine->rescan(id);
        QTRY_COMPARE(contents(b.folder()).value("x.txt"), QByteArray("modifié chez A"));
        const QString copy = "x.sync-conflict-" +
                             QDateTime::fromMSecsSinceEpoch(t - 60000).toString("yyyyMMdd-HHmmss") + "-b.txt";
        QCOMPARE(contents(b.folder()).value(copy), QByteArray("modifié chez B, pas encore vu"));
        QVERIFY(synced(id));
    }

    void unchangedBlocksAreReused()
    {
        Device &a = device("A"), &b = device("B");
        QByteArray big;
        for (int i = 0; i < 4; ++i)
            big += QByteArray(BlockBytes, char('a' + i));
        write(in(a, "grand.bin"), big);
        const QString id = shareAToB({"a.txt"});
        QVERIFY(!id.isEmpty());
        QVERIFY(synced(id));
        m_net->sent.clear();
        write(in(a, "grand.bin"), big + "la suite");
        a.engine->rescan(id);
        QTRY_COMPARE(contents(b.folder()).value("grand.bin"), big + "la suite");
        QCOMPARE(m_net->sent.value(QStringLiteral("binary-%1").arg(Protocol::FolderBlockFrame)), 1);
    }

    void sendOnlyAndReceiveOnly()
    {
        Device &a = device("A"), &b = device("B"), &c = device("C");
        write(in(a, "a.txt"), "a");
        const QString id = a.engine->addFolder(a.folder(), "Partagé", FolderType::SendReceive, {"B", "C"});
        m_net->link("A", "B");
        m_net->link("A", "C");
        QTRY_COMPARE(b.engine->offers().size(), 1);
        QTRY_COMPARE(c.engine->offers().size(), 1);
        write(in(c, "de-c.txt"), "c");
        QVERIFY(b.engine->acceptOffer("A", id, b.folder(), FolderType::ReceiveOnly));
        QVERIFY(c.engine->acceptOffer("A", id, c.folder(), FolderType::SendOnly));
        // Envoi seul : ce que C a part, rien de A n'est appliqué chez C
        QTRY_COMPARE(contents(a.folder()).value("de-c.txt"), QByteArray("c"));
        QTRY_COMPARE(contents(b.folder()).value("a.txt"), QByteArray("a"));
        QTest::qWait(300);
        QVERIFY(!QFile::exists(in(c, "a.txt")));
        // Réception seule : une modification faite chez B n'est pas annoncée, et cède à la version suivante de A
        write(in(b, "a.txt"), "changé chez B");
        b.engine->rescan(id);
        QTest::qWait(300);
        QCOMPARE(contents(a.folder()).value("a.txt"), QByteArray("a"));
        write(in(a, "a.txt"), "version 2 de A");
        a.engine->rescan(id);
        QTRY_COMPARE(contents(b.folder()).value("a.txt"), QByteArray("version 2 de A"));
        QCOMPARE(kept(b.folder()).size(), 1);
        QCOMPARE(kept(b.folder()).first(), QByteArray("changé chez B")); // gardée
    }

    void ignoredAndUnmountedAreLeftAlone()
    {
        Device &a = device("A"), &b = device("B");
        write(in(b, ".p2pchat-ignore"), "*.log\n");
        write(in(a, "journal.log"), "j");
        const QString id = shareAToB({"a.txt"});
        QVERIFY(!id.isEmpty());
        QTRY_VERIFY(QFile::exists(in(b, "a.txt")));
        QTest::qWait(300);
        QVERIFY(!QFile::exists(in(b, "journal.log")));
        QVERIFY(b.engine->pullState(id).problems.isEmpty());
        // Sans sa marque (démonté ?), rien n'est écrit ni supprimé
        QVERIFY(QFile::remove(in(b, MarkerName)));
        write(in(a, "nouveau.txt"), "n");
        QVERIFY(QFile::remove(in(a, "a.txt")));
        a.engine->rescan(id);
        QTRY_VERIFY(b.engine->remoteIndex(id, "A")->entry("nouveau.txt"));
        QTest::qWait(400);
        QVERIFY(!QFile::exists(in(b, "nouveau.txt")));
        QVERIFY(QFile::exists(in(b, "a.txt")));
        QVERIFY(!b.engine->lastScan(id)->error.isEmpty());
    }

    void receivedPathsStayInTheFolder()
    {
        const QString id = shareAToB({"a.txt"});
        QVERIFY(!id.isEmpty());
        Device &a = device("A"), &b = device("B");
        QVERIFY(synced(id));
        // Un fichier porte chez B le nom d'un dossier de A : rien n'est écrasé, de part et d'autre
        write(in(b, "bloc"), "fichier de B");
        write(in(a, "bloc/y.txt"), "y");
        b.engine->rescan(id);
        a.engine->rescan(id);
        QTRY_VERIFY(!b.engine->pullState(id).problems.isEmpty());
        QTRY_VERIFY(!a.engine->pullState(id).problems.isEmpty());
        QCOMPARE(b.engine->pullState(id).problems.constFirst().path, QString("bloc/y.txt"));
        QCOMPARE(contents(b.folder()).value("bloc"), QByteArray("fichier de B"));
        QCOMPARE(contents(a.folder()).value("bloc/y.txt"), QByteArray("y"));
#ifdef Q_OS_UNIX
        // Un dossier remplacé chez B par un lien vers ailleurs : rien n'est écrit au travers
        QTemporaryDir outside;
        QVERIFY(QFile::link(outside.path(), in(b, "liens")));
        write(in(a, "liens/x.txt"), "x");
        a.engine->rescan(id);
        QTRY_VERIFY(b.engine->pullState(id).problems.size() == 2);
        QVERIFY(QDir(outside.path()).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
#endif
    }

    void failedFileIsRetried()
    {
        Device &a = device("A"), &b = device("B");
        const QString id = shareAToB({"a.txt"});
        QVERIFY(!id.isEmpty());
        QVERIFY(synced(id));
        b.engine->setRetryDelay(300);
        // A refuse le second morceau (trop de demandes, fichier changé…) : rien n'est mis en place, c'est signalé
        bool refuse = true;
        m_net->tamper = [this, &refuse](const QString &from, const QString &, QJsonObject &m) {
            if (refuse && from == "B" && m.value("t").toString() == "self-fs-breq" && m.value("i").toInt() == 1) {
                m.insert("t", "perdu");
                m_net->deliver("A", "B", {{"t", "self-fs-no"}, {"r", m.value("r")}});
            }
        };
        write(in(a, "grand.bin"), QByteArray(BlockBytes, 'x') + QByteArray(BlockBytes, 'y'));
        a.engine->rescan(id);
        QTRY_VERIFY(!b.engine->pullState(id).problems.isEmpty());
        QCOMPARE(b.engine->pullState(id).problems.constFirst().path, QString("grand.bin"));
        QVERIFY(!QFile::exists(in(b, "grand.bin")));
        QVERIFY(QDir(in(b, TempDirName)).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
        // Réessayé plus tard
        refuse = false;
        QTRY_COMPARE(contents(b.folder()).value("grand.bin"), QByteArray(BlockBytes, 'x') + QByteArray(BlockBytes, 'y'));
        QTRY_VERIFY(b.engine->pullState(id).problems.isEmpty());
    }

    void backgroundScansAndWatching()
    {
        // Comme dans l'application : parcours dans un autre fil, dossiers surveillés
        Device &a = device("A"), &b = device("B");
        for (Device *d : {&a, &b}) {
            d->engine->setBackgroundScans(true);
            d->engine->setWatching(true);
        }
        QByteArray big;
        for (int i = 0; i < 6; ++i)
            big += QByteArray(BlockBytes, char('a' + i));
        write(in(a, "grand.bin"), big);
        write(in(a, "docs/a.txt"), "a");
        const QString id = a.engine->addFolder(a.folder(), "Documents", FolderType::SendReceive, {"B"});
        QVERIFY(!id.isEmpty());
        QVERIFY(a.engine->scanning(id)); // le résultat arrive par la boucle d'événements
        QCOMPARE(a.engine->localIndex(id)->size(), 0);
        QTRY_COMPARE(a.engine->localIndex(id)->size(), 2);
        QVERIFY(!a.engine->scanning(id));
        m_net->link("A", "B");
        QTRY_COMPARE(b.engine->offers().size(), 1);
        QVERIFY(b.engine->acceptOffer("A", id, b.folder(), FolderType::SendReceive));
        QTRY_COMPARE_WITH_TIMEOUT(contents(b.folder()), contents(a.folder()), 10000);
#ifndef Q_OS_WIN
        // Changé chez A sans rien demander : vu par la surveillance, et B le reçoit
        QTRY_VERIFY(a.engine->watched(id));
        QTRY_VERIFY(b.engine->watched(id));
        write(in(a, "docs/a.txt"), "modifié chez A");
        QTRY_COMPARE_WITH_TIMEOUT(contents(b.folder()).value("docs/a.txt"), QByteArray("modifié chez A"), 10000);
        write(in(a, "docs/nouveau/n.txt"), "n"); // un nouveau sous-dossier, surveillé à son tour
        QTRY_COMPARE_WITH_TIMEOUT(contents(b.folder()).value("docs/nouveau/n.txt"), QByteArray("n"), 10000);
        write(in(a, "docs/nouveau/m.txt"), "m");
        QTRY_COMPARE_WITH_TIMEOUT(contents(b.folder()).value("docs/nouveau/m.txt"), QByteArray("m"), 10000);
#endif
        // Retiré pendant un parcours : son résultat n'arrive nulle part
        a.engine->rescan(id);
        QVERIFY(a.engine->scanning(id));
        a.engine->removeFolder(id);
        QTest::qWait(200);
        QVERIFY(!a.engine->folder(id));
        // Détruit pendant un parcours : il attend qu'il s'arrête
        write(a.folder("autre") + "/grand.bin", big + big);
        const QString other = a.engine->addFolder(a.folder("autre"), "Autre", FolderType::SendReceive, {"B"});
        QVERIFY(a.engine->scanning(other));
        a.start();
        QVERIFY(a.engine->folder(other));
    }

    void foldersAreKeptSealed()
    {
        Device &a = device("A");
        write(QDir(a.folder()).filePath("a.txt"), "a");
        const QString id = a.engine->addFolder(a.folder(), "Documents secrets", FolderType::SendOnly, {"B"});
        QVERIFY(!id.isEmpty());
        {
            QFile list(QDir(a.data()).filePath("folders.json")); // refermé aussitôt : Windows ne remplace pas un fichier ouvert
            QVERIFY(list.open(QIODevice::ReadOnly));
            QVERIFY(!list.readAll().contains("Documents"));
        }
        a.start();
        QCOMPARE(a.engine->folders().size(), 1);
        QCOMPARE(a.engine->folder(id)->type, FolderType::SendOnly);
        QCOMPARE(a.engine->folder(id)->devices, QStringList{"B"});
        QCOMPARE(a.engine->localIndex(id)->size(), 1);
        // Emboîtés : refusé
        QString error;
        QVERIFY(a.engine->addFolder(QDir(a.folder()).filePath("sous"), {}, FolderType::SendReceive, {}, &error).isEmpty());
        QVERIFY(!error.isEmpty());
        QVERIFY(a.engine->addFolder(a.dir.path(), {}, FolderType::SendReceive, {}, &error).isEmpty());
        // Retiré : plus synchronisé, les fichiers restent
        a.engine->removeFolder(id);
        QVERIFY(a.engine->folders().isEmpty());
        QVERIFY(QFile::exists(QDir(a.folder()).filePath("a.txt")));
        a.start();
        QVERIFY(a.engine->folders().isEmpty());

        // Liste chiffrée commençant par « { » (une fois sur 256) : pas prise pour une liste en clair
        const QString kept = a.engine->addFolder(a.folder(), "Documents", FolderType::SendReceive, {"B"});
        QVERIFY(!kept.isEmpty());
        QByteArray sealed;
        for (int i = 0; i < 20000 && !sealed.startsWith('{'); ++i) {
            a.engine->setPaused(kept, i % 2 == 0);
            QFile f(QDir(a.data()).filePath("folders.json"));
            QVERIFY(f.open(QIODevice::ReadOnly));
            sealed = f.readAll();
        }
        QVERIFY(sealed.startsWith('{'));
        const bool paused = a.engine->folder(kept)->paused;
        a.start();
        QVERIFY(a.engine->folder(kept));
        QCOMPARE(a.engine->folder(kept)->paused, paused);
    }
};

QTEST_GUILESS_MAIN(TestFolderSync)
#include "tst_foldersync.moc"
