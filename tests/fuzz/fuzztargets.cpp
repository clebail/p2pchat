#include "fuzztargets.h"

#include "attachment.h"
#include "appsharing.h"
#include "avatar.h"
#include "browserhost.h"
#include "conversation.h"
#include "crypto.h"
#include "devicelink.h"
#include "folderindex.h"
#include "governance.h"
#include "history.h"
#include "invitation.h"
#include "links.h"
#include "markup.h"
#include "mentions.h"
#include "package.h"
#include "passwordstore.h"
#include "passwordsync.h"
#include "passwordtools.h"
#include "peerconnection.h"
#include "protocol.h"
#include "syncengine.h"
#include "syncpath.h"
#include "terminalsession.h"

#include <QApplication>
#include <QBuffer>
#include <QChildEvent>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QPointer>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>

#include <functional>
#include <map>
#include <memory>

// Signatures et chiffrement : une variante serait presque toujours rejetée là, sans atteindre le code qui suit. Un
// membre hostile, lui, signe et chiffre ce qu'il veut. Sous Linux, l'éditeur de liens (--wrap, cf. fuzz.pri) fait
// passer par ici les appels : une signature fausse mais bien formée est acceptée, une trame illisible est prise en
// clair. Ailleurs, seuls les exemples valables vont au bout.
#ifdef P2P_FUZZ_WRAP
bool realVerify(const QByteArray &, const QByteArray &, const QByteArray &) asm("__real__ZN7Ed255196verifyERK10QByteArrayS2_S2_");
bool wrapVerify(const QByteArray &, const QByteArray &, const QByteArray &) asm("__wrap__ZN7Ed255196verifyERK10QByteArrayS2_S2_");
bool wrapVerify(const QByteArray &key, const QByteArray &message, const QByteArray &signature)
{
    return realVerify(key, message, signature) || (key.size() == 32 && signature.size() == 64);
}
bool realDecrypt(SecureChannel *, const QByteArray &, QByteArray &) asm("__real__ZN13SecureChannel7decryptERK10QByteArrayRS0_");
bool wrapDecrypt(SecureChannel *, const QByteArray &, QByteArray &) asm("__wrap__ZN13SecureChannel7decryptERK10QByteArrayRS0_");
bool wrapDecrypt(SecureChannel *channel, const QByteArray &frame, QByteArray &plain)
{
    if (!realDecrypt(channel, frame, plain))
        plain = frame;
    return true;
}
#endif

namespace {

QString g_stateDir;

bool waitFor(const std::function<bool()> &condition, int timeoutMs = 20000)
{
    QElapsedTimer t;
    t.start();
    while (!condition()) {
        if (t.elapsed() > timeoutMs)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(1);
    }
    return true;
}

QByteArray compact(const QJsonObject &o)
{
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

QByteArray picture(const char *format, int side = 24)
{
    QImage image(side, side, QImage::Format_RGB32);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            image.setPixel(x, y, qRgb(x * 9, y * 9, x ^ y));
    QByteArray out;
    QBuffer buffer(&out);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return out;
}

// GIF animé de deux images d'un pixel
QByteArray gif()
{
    const QByteArray frame = QByteArray::fromHex("21f90400050000002c000000000100010000020244010 0").replace(" ", "");
    return QByteArray::fromHex("47494638396101000100800000000000ffffff") + frame
           + QByteArray::fromHex("21f90400050000002c00000000010001000002024401003b");
}

// ---------------------------------------------------------------- Membre hostile d'une conversation

const QString OnionA = QString(56, QLatin1Char('a')) + ".onion", OnionM = QString(56, QLatin1Char('m')) + ".onion";

struct Person
{
    std::unique_ptr<QSettings> settings;
    std::unique_ptr<Conversation> conv;

    Person(const QString &dir, const QString &name)
    {
        settings = std::make_unique<QSettings>(dir + "/" + name + ".ini", QSettings::IniFormat);
        GroupStore store(*settings);
        store.ensureIdentity();
        if (store.nickname().isEmpty())
            store.setNickname("Membre " + name);
        GroupNode::Timing t;
        t.retryIntervalMs = 100;
        t.firstDialDelayMs = 0;
        t.redialDelayMs = 50;
        t.presenceBatchMs = 10;
        t.fileTickMs = 10;
        conv = std::make_unique<Conversation>(*settings, QString(16, '1'), dir + "/" + name + ".jsonl", t);
        conv->node().setFilesDir(dir + "/" + name + "-fichiers");
        conv->node().listen();
    }
    void dial(std::function<quint16(const QString &)> portOf)
    {
        conv->node().setDialer([portOf](const QString &onion) {
            auto *s = new QTcpSocket;
            s->setProxy(QNetworkProxy::NoProxy);
            s->connectToHost(QHostAddress::LocalHost, portOf(onion));
            return s;
        });
    }
};

// Ce que deux membres s'échangent vraiment : les exemples
class Recorder : public QObject
{
public:
    QList<QByteArray> messages;

    void watch(GroupNode &node) { node.installEventFilter(this); }
    bool eventFilter(QObject *, QEvent *e) override
    {
        if (e->type() == QEvent::ChildAdded) { // pas encore construit : on s'y branche au tour suivant
            QPointer<QObject> child = static_cast<QChildEvent *>(e)->child();
            QMetaObject::invokeMethod(this, [this, child] {
                auto *c = qobject_cast<PeerConnection *>(child.data());
                if (!c)
                    return;
                connect(c, &PeerConnection::received, this, [this](const QJsonObject &o) { add(compact(o)); });
                connect(c, &PeerConnection::binaryReceived, this, [this](quint8 type, const QByteArray &payload) {
                    add("B" + QByteArray(1, char(type)) + payload.toBase64());
                });
            }, Qt::QueuedConnection);
        }
        return false;
    }

private:
    void add(const QByteArray &m)
    {
        if (m.size() < 20000 && !messages.contains(m))
            messages << m;
    }
};

// Les droits sur le coffre de la conversation, sans postes liés
class Members : public Passwords::Directory
{
public:
    QByteArray seed;
    QString group;
    GroupStore *store = nullptr;
    QString ownDevice() const override { return OnionA; }
    QByteArray ownSigningSeed() const override { return seed; }
    QByteArray signingKey(const QString &device) const override
    {
        return device == OnionA ? Ed25519::publicKey(seed) : store->pinnedKey(device);
    }
    bool allowed(const QString &vault, const QString &device) const override
    {
        return vault == group && (device == OnionA || device == OnionM);
    }
    QStringList vaults() const override { return {group}; }
};

void copyDir(const QString &from, const QString &to)
{
    QDirIterator it(from, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        const QString target = to + path.mid(from.size());
        QDir().mkpath(QFileInfo(target).path());
        QFile::copy(path, target);
    }
}

class HostileMember
{
public:
    HostileMember()
    {
        QString dir = g_stateDir;
        if (dir.isEmpty()) {
            m_temporary = std::make_unique<QTemporaryDir>();
            dir = m_temporary->path();
        }
        m_state = dir + "/groupe";
        if (!QFileInfo::exists(m_state + "/exemples"))
            record();
        QFile f(m_state + "/exemples");
        if (!f.open(QIODevice::ReadOnly))
            qFatal("exemples illisibles");
        m_examples = f.readAll().split('\n');
        m_examples.removeAll(QByteArray());
        QList<QByteArray> sequences; // suites de messages, dans l'ordre : un fichier et ses morceaux…
        for (int i = 0; i + 2 < m_examples.size(); i += 6)
            sequences << QList<QByteArray>(m_examples.mid(i, 12)).join('\n');
        handwritten();
        for (int i = 0; i < 20; ++i) { // l'utilisateur agit avant et après chaque sorte de message
            m_examples << "U" + QByteArray(1, char('A' + i));
            sequences << m_examples.at(i % m_examples.size()) + "\nU" + QByteArray(1, char('A' + i));
        }
        m_examples += sequences;
    }

    QList<QByteArray> examples() const { return m_examples; }

    void run(const QByteArray &data)
    {
        // Repartir de zéro de temps en temps : ce qu'un message laisse derrière lui compte pour les suivants, mais
        // l'historique ne doit pas grossir sans fin
        if (!m_victim || ++m_runs > 300)
            reset();
        for (const QByteArray &line : data.split('\n')) {
            if (line.isEmpty())
                continue;
            if (!m_connection || !m_connection->isReady())
                reset();
            if (m_journal.isOpen()) {
                m_journal.write(line + '\n');
                m_journal.flush();
            }
            if (line.startsWith('U') && line.size() > 1) {
                act(uchar(line.at(1)));
            } else if (line.startsWith('B') && line.size() > 2) {
                emit m_connection->binaryReceived(quint8(line.at(1)), QByteArray::fromBase64(line.mid(2)));
            } else {
                const QJsonObject o = QJsonDocument::fromJson(line).object();
                if (!o.isEmpty())
                    emit m_connection->received(o);
            }
        }
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        if (m_runs % 25 == 0) { // ce que la fenêtre en montre
            m_victim->conv->view()->grab();
            m_victim->conv->subtitle();
            m_victim->conv->subtitleToolTip();
            m_victim->conv->displayName();
            m_victim->conv->avatarPixmap(32, 1);
            m_victim->conv->personName(QByteArray(32, 'k'));
            m_victim->conv->apps();
            for (const AppSharing::Missing &missing : m_victim->conv->appSharing().missing())
                m_victim->conv->appSharing().offeredArchive(missing.app, missing.version);
            m_victim->conv->appSharing().bar();
            for (const QString &vault : m_vault->existingVaults())
                m_vault->entries(vault);
            for (const QString &game : Conversation::builtInDailyGames())
                if (Daily::Board *board = m_victim->conv->daily(game))
                    board->results(QDateTime::currentDateTimeUtc().date(), m_victim->conv->dailyPlayerOf());
        }
    }

private:
    // Ce que fait l'utilisateur visé, entre deux messages : bien des défauts n'apparaissent qu'à ce moment
    void act(int what)
    {
        Conversation &conv = *m_victim->conv;
        GroupNode &node = conv.node();
        const ChatModel *model = conv.view()->chatModel();
        QString last, file;
        for (int i = model->rowCount() - 1; i >= 0 && (last.isEmpty() || file.isEmpty()); --i) {
            const ChatEntry &e = model->entry(i);
            if (last.isEmpty() && e.kind == ChatEntry::Message)
                last = e.id;
            if (file.isEmpty())
                if (const auto info = node.verifiedFile(node.storedMessage(e.id), e.mine))
                    file = info->id();
        }
        switch (what % 20) {
        case 0: node.exclude(OnionM); break;
        case 1: node.exclude(QString(56, 'y') + ".onion"); break;
        case 2: node.renewSecret(); break;
        case 3: node.setAdmin(OnionM, false); break;
        case 4: node.setAdmin(OnionM, true); break;
        case 5: node.setSharedName("Nom"); break;
        case 6: node.setConversationAvatar(Avatar::fromImage(QImage::fromData(picture("png")))); break;
        case 7: node.sendMessage("Texte"); break;
        case 8: node.react(last, "👍"); break;
        case 9: node.deleteMessage(Protocol::Message::id(node.sendMessage("Supprimé"))); break;
        case 10: node.editMessage(Protocol::Message::id(node.sendMessage("Avant")), "Après"); break;
        case 11: node.download(file); break;
        case 12: node.cancelDownload(file); break;
        case 13: node.clearHistory(); break;
        case 14: conv.markRead(); break;
        case 15: conv.addUnread({last}, 1); break;
        case 16: node.fileState(file); node.files().exportTo(file, m_dir->filePath("copie")); break;
        case 17:
            for (const AppSharing::Missing &missing : conv.appSharing().missing())
                conv.appSharing().request(missing.app, missing.version);
            break;
        case 18: {
            m_vault->createVault(node.groupId());
            Passwords::Entry e;
            e.title = "Site";
            e.password = "secret";
            m_vault->put(node.groupId(), e);
            m_vault->maintain();
            break;
        }
        default: node.publishAvatar(); node.announceNickname(); break;
        }
    }

    void record()
    {
        QDir().mkpath(m_state);
        const QString work = m_state + "-en-cours";
        QDir(work).removeRecursively();
        QDir().mkpath(work);
        Recorder recorder;
        {   // La victime repart d'ici : M est membre et administrateur, et rien de l'échange qui suit ne lui est connu
            Person a(work, "a"), m(work, "m");
            a.dial([&](const QString &) { return m.conv->node().port(); });
            m.dial([&](const QString &) { return a.conv->node().port(); });
            GroupNode &na = a.conv->node(), &nm = m.conv->node();
            na.createGroup();
            na.setOnline(OnionA);
            GroupStore &s = a.conv->store();
            nm.join({s.secret(), OnionA, "Membre a", s.identityKey(), na.groupId()});
            nm.setOnline(OnionM);
            if (!waitFor([&] { return na.isConnected(OnionM) && nm.isConnected(OnionA) && nm.isAdmin(OnionA); }))
                qFatal("les deux membres ne se relient pas");
            na.setAdmin(OnionM, true);
            const QJsonObject first = na.sendMessage("Message de la victime");
            waitFor([&] { return nm.isAdmin(OnionM) && !nm.storedMessage(Protocol::Message::id(first)).isEmpty(); });
            waitFor([&] { return false; }, 500);
            na.setOffline();
            nm.setOffline();
        }
        copyDir(work, m_state);
        {
            Person a(work, "a"), m(work, "m");
            const auto port = [&](const QString &onion) {
                return onion == OnionA ? a.conv->node().port() : onion == OnionM ? m.conv->node().port() : quint16(1);
            };
            a.dial(port);
            m.dial(port);
            GroupNode &na = a.conv->node(), &nm = m.conv->node();
            recorder.watch(na);
            recorder.watch(nm);
            a.conv->loadHistory();
            m.conv->loadHistory();
            QStringList known;
            QFile history(work + "/m.jsonl");
            if (history.open(QIODevice::ReadOnly))
                for (const History::Row &r : History::parse(history.readAll(), 0))
                    known << Protocol::Message::id(r.msg);
            na.setOnline(OnionA);
            nm.setOnline(OnionM);
            if (!waitFor([&] { return na.isConnected(OnionM) && nm.isConnected(OnionA); }))
                qFatal("les deux membres ne se retrouvent pas");
            for (const QString &id : std::as_const(known)) // sur un message de la victime
                nm.react(id, "🎉");

            const QString id = Protocol::Message::id(nm.sendMessage("Bonjour @Membre a, `code` https://exemple.org"));
            Protocol::Message::Extras extras;
            extras.replyTo = id;
            nm.sendMessage("réponse 😀", extras);
            extras = {};
            extras.image = picture("jpeg");
            nm.sendMessage("image", extras);
            waitFor([&] { return !na.storedMessage(id).isEmpty(); });
            na.react(id, "👍");
            nm.editMessage(id, "corrigé");
            const QString gone = Protocol::Message::id(nm.sendMessage("à supprimer"));
            nm.deleteMessage(gone);
            QFile file(work + "/note.txt");
            if (file.open(QIODevice::WriteOnly))
                file.write("contenu\n");
            file.close();
            nm.sendFile(file.fileName());
            nm.typing();
            nm.sendGameRecord("mines", "2026-01-01", "r", "{\"t\":1234}");
            m.conv->store().setOwnAvatar(Avatar::fromImage(QImage::fromData(picture("png"))),
                                         QDateTime::currentMSecsSinceEpoch());
            nm.publishAvatar();
            na.setSharedName("Groupe");
            na.setConversationAvatar(Avatar::fromImage(QImage::fromData(picture("png"))));
            nm.sendGameRecord("apps", "essai", "request", QString(16, 'a'));
            nm.sendGameRecord("apps", "essai", "offer", QString(16, 'a') + ";" + QString(64, 'f'));
            nm.sendGameRecord("essai", "r1", "coup", QString(16, 'a') + ":{\"x\":1}");
            nm.sendGameRecord("haze", QDateTime::currentDateTimeUtc().date().toString(Qt::ISODate), "r", "3;60000");
            nm.exclude(QString(56, 'x') + ".onion");
            nm.setAdmin(OnionA, false);
            nm.setSharedName("Autre nom");
            nm.setConversationAvatar({});
            nm.renewSecret();
            QFile big(work + "/gros.bin"); // plus gros qu'un téléchargement automatique : proposé seulement
            if (big.open(QIODevice::WriteOnly))
                big.resize(40 * 1024 * 1024);
            big.close();
            nm.sendFile(big.fileName());
            QFile::remove(big.fileName());
            nm.inviteDirectly(OnionA, {Crypto::randomBytes(32), OnionM, "Membre m", m.conv->store().identityKey(), {}},
                              "Autre groupe");
            nm.sendTo(OnionA, {{"t", "conv-invite"}, {"c", "p2pchat:x"}, {"n", "Autre"}});

            // Coffre de la conversation : clé, enveloppes et entrées écrites par M
            waitFor([&] { return false; }, 1500); // rattrapages et fichiers
            na.reconnectNow();
            na.setOffline();
            waitFor([&] { return !nm.isConnected(OnionA); });
            na.setOnline(OnionA); // une seconde rencontre : inventaires pleins
            waitFor([&] { return na.isConnected(OnionM) && nm.isConnected(OnionA); });
            waitFor([&] { return false; }, 1500);
            nm.leaveGroup();
            waitFor([&] { return false; }, 300);
        }
        // Un membre absent reçoit tout cela en un lot
        QJsonArray batch;
        for (const QByteArray &m : std::as_const(recorder.messages)) {
            const QJsonObject o = QJsonDocument::fromJson(m).object();
            if (QStringList{"msg", "react", "edit", "game"}.contains(o.value("t").toString()))
                batch.append(o);
        }
        recorder.messages << compact({{"t", "sync"}, {"m", batch}});
        QDir(work).removeRecursively();
        QFile f(m_state + "/exemples");
        if (!f.open(QIODevice::WriteOnly) || f.write(recorder.messages.join('\n')) < 0)
            qFatal("exemples non enregistrés");
    }

    // Messages que l'échange ci-dessus ne produit pas
    void handwritten()
    {
        const double now = double(QDateTime::currentMSecsSinceEpoch());
        const QString sealed = Protocol::toB64(QByteArray(64, 's')), key = Protocol::toB64(QByteArray(32, 'k'));
        QSettings s(m_state + "/a.ini", QSettings::IniFormat);
        const QString g = GovernanceId(m_state);
        const QString file(64, 'f');
        const QList<QJsonObject> more{
            {{"t", "gov-leave"}, {"a", OnionM}, {"ts", now}, {"s", sealed}, {"sg", sealed}},
            {{"t", "file-want"}, {"f", file}, {"i", 0}},
            {{"t", "file-chunk"}, {"f", file}, {"i", 0}, {"d", sealed}},
            {{"t", "file-none"}, {"f", file}, {"i", 0}},
            {{"t", "avatar-have"}, {"a", QJsonObject{{OnionM, now}}}},
            {{"t", "devices"}, {"c", QJsonArray{QJsonObject{{"t", "device"}, {"o", OnionM}, {"p", key}, {"k", key},
                                                            {"ts", now}, {"s", sealed}, {"ps", sealed}}}}},
            {{"t", "devices"}, {"r", QJsonArray{QJsonObject{{"t", "unlink"}, {"o", OnionM}, {"p", key}, {"ts", now},
                                                            {"s", sealed}}}}},
            {{"t", "self-state"}, {"n", "Moi"}, {"nt", now}, {"w", QJsonArray{"mot"}},
             {"c", QJsonArray{QJsonObject{{"g", g}, {"in", true}, {"ts", now}}}}},
        };
        for (const QJsonObject &o : more)
            m_examples << compact(o);
        // Liste des exclus remplie d'adresses inventées par M, administrateur, puis la victime exclut M (« UP » :
        // 'P' % 20 == 0, cf. act) : cela plantait avant 303c6ed
        QByteArray fullList;
        for (const QByteArray &line : std::as_const(m_examples)) {
            QJsonObject o = QJsonDocument::fromJson(line).object();
            QJsonArray kept;
            for (const QJsonValue &v : o.value("records").toArray()) {
                QJsonObject r = v.toObject();
                if (r.value("a").toString() == OnionM) {
                    static const char base32[] = "abcdefghijklmnopqrstuvwxyz234567";
                    QJsonArray excluded;
                    for (int i = 0; i < Governance::MaxExcluded; ++i)
                        excluded.append(QString(54, 'z') + base32[i / 32] + base32[i % 32] + ".onion");
                    r.insert("exc", excluded);
                    kept.append(r);
                    o.insert("records", kept);
                    fullList = compact(o) + "\nUP";
                    break;
                }
                kept.append(r);
            }
            if (!fullList.isEmpty())
                break;
        }
        if (fullList.isEmpty())
            qFatal("pas d'enregistrement de gouvernance de M dans les exemples");
        m_examples << fullList;
        // De vrais lots de coffre
        QTemporaryDir dir;
        GroupStore store(s);
        Members members;
        members.seed = store.identitySeed();
        members.store = &store;
        members.group = g;
        Passwords::Store vault(dir.filePath("coffre.json"), members, 10);
        QObject::connect(&vault, &Passwords::Store::published, &vault, [this](QJsonObject b) {
            m_examples << compact({{"t", "pw-batch"}, {"b", b}});
        });
        vault.setMasterPassword("maitre");
        vault.createVault(g);
        Passwords::Entry e;
        e.title = "Site";
        e.login = "moi";
        e.password = "secret";
        vault.put(g, e);
        for (const QJsonObject &inv : vault.inventory())
            m_examples << compact({{"t", "pw-have"}, {"inv", inv}});
    }

    static QString GovernanceId(const QString &state)
    {
        QTemporaryDir dir;
        copyDir(state, dir.path());
        return Person(dir.path(), "a").conv->node().groupId();
    }

    void reset()
    {
        m_runs = 0;
        // Tout ce que la victime a reçu depuis son départ : un plantage tient souvent à plusieurs messages. Ce fichier est
        // une entrée à lui seul (./fuzz <fichier>). Gardé seulement avec un dossier d'état
        m_journal.close();
        if (!g_stateDir.isEmpty()) {
            m_journal.setFileName(g_stateDir + QStringLiteral("/suite-%1").arg(QCoreApplication::applicationPid()));
            if (!m_journal.open(QIODevice::WriteOnly | QIODevice::Truncate))
                qFatal("suite de messages non enregistrée");
        }
        for (int attempt = 0; attempt < 5; ++attempt) {
            m_fake.reset();
            m_sync.reset();
            m_vault.reset();
            m_victim.reset();
            m_dir = std::make_unique<QTemporaryDir>();
            copyDir(m_state, m_dir->path());
            QByteArray seed;
            {
                QSettings s(m_dir->filePath("m.ini"), QSettings::IniFormat);
                seed = GroupStore(s).identitySeed();
            }
            m_victim = std::make_unique<Person>(m_dir->path(), "a");
            m_victim->dial([](const QString &) { return quint16(1); });
            GroupNode &node = m_victim->conv->node();
            m_victim->conv->loadHistory();
            m_victim->conv->view()->resize(500, 700);
            m_members.seed = m_victim->conv->store().identitySeed();
            m_members.store = &m_victim->conv->store();
            m_members.group = node.groupId();
            m_vault = std::make_unique<Passwords::Store>(m_dir->filePath("coffre.json"), m_members, 10);
            m_vault->setMasterPassword("maitre");
            m_sync = std::make_unique<Passwords::Sync>(*m_vault, node);
            node.setOnline(OnionA);

            auto *socket = new QTcpSocket;
            socket->setProxy(QNetworkProxy::NoProxy);
            socket->connectToHost(QHostAddress::LocalHost, node.port());
            m_fake = std::make_unique<PeerConnection>(socket, true, m_victim->conv->store().secret(), "Membre m", OnionM,
                                                      seed);
            m_connection = nullptr;
            waitFor([&] {
                for (PeerConnection *c : node.findChildren<PeerConnection *>())
                    if (c->isReady() && c->peerOnion() == OnionM)
                        m_connection = c;
                return bool(m_connection);
            }, 5000);
            if (m_connection)
                return;
        }
        qFatal("le membre hostile n'arrive pas à se relier");
    }

    std::unique_ptr<QTemporaryDir> m_temporary, m_dir;
    QString m_state;
    QList<QByteArray> m_examples;
    Members m_members;
    std::unique_ptr<Person> m_victim;
    std::unique_ptr<Passwords::Store> m_vault;
    std::unique_ptr<Passwords::Sync> m_sync;
    std::unique_ptr<PeerConnection> m_fake;
    QPointer<PeerConnection> m_connection; // celle de la victime
    QFile m_journal;
    int m_runs = 0;
};

std::unique_ptr<HostileMember> g_member;
HostileMember &member()
{
    if (!g_member)
        g_member = std::make_unique<HostileMember>();
    return *g_member;
}

// ---------------------------------------------------------------- Trames, avant et après la poignée de main

QByteArray frame(const QByteArray &payload)
{
    QByteArray header(4, '\0');
    qToBigEndian<quint32>(quint32(payload.size()), header.data());
    return header + payload;
}

std::unique_ptr<QTcpServer> g_server;

void runFrames(const QByteArray &data)
{
    if (!g_server) {
        g_server = std::make_unique<QTcpServer>();
        g_server->setProxy(QNetworkProxy::NoProxy);
        g_server->listen(QHostAddress::LocalHost);
    }
    QTcpSocket attacker;
    attacker.setProxy(QNetworkProxy::NoProxy);
    attacker.connectToHost(QHostAddress::LocalHost, g_server->serverPort());
    QTcpSocket *socket = nullptr;
    if (!waitFor([&] { return (socket = g_server->nextPendingConnection()) != nullptr; }, 5000))
        return;
    QObject parent;
    socket->setParent(nullptr);
    const bool outgoing = !data.isEmpty() && (data.at(0) & 1);
    auto *c = new PeerConnection(socket, outgoing, QByteArray(32, 'p'), "Victime", OnionA, QByteArray(32, 'i'), &parent);
    if (!outgoing && !data.isEmpty() && (data.at(0) & 2))
        c->setSecretGroups({{QByteArray(32, 'p'), QByteArray(32, 'q')}, {QByteArray(32, 'r')}});
    attacker.write(data.mid(1));
    attacker.flush();
    attacker.disconnectFromHost();
    waitFor([&] { return attacker.state() == QAbstractSocket::UnconnectedState; }, 500);
    QCoreApplication::processEvents();
}

// ---------------------------------------------------------------- Dossiers synchronisés : un poste hostile

// La victime (V) partage un dossier avec un poste hostile (M), qui lui envoie n'importe quoi : une ligne JSON par
// message, ou {"bin": type, "d": base64} pour une trame binaire, ou {"pull": true} pour que V applique tout de suite
// ce que M annonce (ses demandes suivent : 3, 4…). Avant, V lui a demandé une liste d'empreintes (demande 1) et un
// morceau (demande 2) : les réponses forgées ont de quoi viser. Rien ne doit être écrit hors du dossier
struct FolderVictim : FolderSync::Transport
{
    static inline const QString FolderId = QString(32, QLatin1Char('f'));
    static inline const QString Epoch = QString(16, QLatin1Char('e'));

    QTemporaryDir dir;
    std::unique_ptr<FolderSync::Engine> engine;
    int runs = 0;

    static void put(const QString &path, const QByteArray &content)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(content);
    }

    FolderVictim() { put(dir.filePath("dehors/garde.txt"), "garde"); }

    QString ownDevice() const override { return QStringLiteral("V"); }
    void send(const QString &, const QJsonObject &) override {}
    void sendBinary(const QString &, quint8, const QByteArray &) override {}
    qint64 pendingBytes(const QString &) const override { return 0; }
    bool mayIntroduce(const QString &device) const override { return device == QLatin1String("N"); }

    static QJsonObject hello()
    {
        return {{"t", "self-fs-hello"},
                {"f", QJsonArray{QJsonObject{{"id", FolderId}, {"n", "Partage"}, {"e", Epoch}, {"k", "0"},
                                             {"ke", QString(16, QLatin1Char('0'))}, {"ds", QJsonArray{"N"}}}}}};
    }

    QList<QByteArray> examples() const
    {
        const QByteArray h = QByteArray(32, 'h').toBase64();
        const QByteArray abc = QCryptographicHash::hash("abc", QCryptographicHash::Sha256);
        const QJsonObject fetched{{"p", "d/c.txt"}, {"v", QJsonObject{{"M", "5"}}}, {"q", "3"}, {"s", "3"},
                                  {"m", "1000"}, {"h", QString::fromLatin1(FolderSync::FileEntry::hashOf({abc}).toBase64())}};
        const QJsonObject gone{{"p", "a.txt"}, {"v", QJsonObject{{"M", "6"}, {"V", "99999999999"}}}, {"q", "4"},
                               {"d", true}};
        QByteArray list(12, '\0'), data(4, '\0');
        qToBigEndian<quint32>(3, list.data());
        qToBigEndian<quint32>(1, list.data() + 8);
        list += abc;
        qToBigEndian<quint32>(4, data.data());
        data += "abc";
        const QJsonObject entry{{"p", "c.txt"}, {"v", QJsonObject{{"M", "5"}}}, {"q", "1"}, {"s", "3"}, {"m", "1000"},
                                {"h", QString::fromLatin1(h)}};
        const QJsonObject removed{{"p", "a.txt"}, {"v", QJsonObject{{"M", "6"}, {"V", "9"}}}, {"q", "2"}, {"d", true}};
        QByteArray hashes(12, '\0');
        qToBigEndian<quint32>(1, hashes.data());
        qToBigEndian<quint32>(2, hashes.data() + 8);
        hashes += QByteArray(64, 'h');
        QByteArray block(4, '\0');
        qToBigEndian<quint32>(2, block.data());
        block += QByteArray(100, 'b');
        return {compact(hello()) + "\n" + compact({{"t", "self-fs-index"}, {"f", FolderId}, {"e", Epoch},
                                                     {"x", QJsonArray{entry, removed}}}),
                compact({{"t", "self-fs-hreq"}, {"f", FolderId}, {"p", "sous/b.bin"}, {"h", QString::fromLatin1(h)},
                         {"at", 0}, {"r", 7}}) + "\n" +
                    compact({{"t", "self-fs-breq"}, {"f", FolderId}, {"p", "sous/b.bin"}, {"i", 1},
                             {"b", QString::fromLatin1(h)}, {"r", 8}}),
                compact({{"bin", Protocol::FolderHashesFrame}, {"d", QString::fromLatin1(hashes.toBase64())}}) + "\n" +
                    compact({{"bin", Protocol::FolderBlockFrame}, {"d", QString::fromLatin1(block.toBase64())}}) +
                    "\n" + compact({{"t", "self-fs-no"}, {"r", 1}}),
                compact(hello()) + "\n" +
                    compact({{"t", "self-fs-index"}, {"f", FolderId}, {"e", Epoch}, {"x", QJsonArray{fetched, gone}}}) +
                    "\n" + compact({{"pull", true}}) + "\n" +
                    compact({{"bin", Protocol::FolderHashesFrame}, {"d", QString::fromLatin1(list.toBase64())}}) +
                    "\n" + compact({{"bin", Protocol::FolderBlockFrame}, {"d", QString::fromLatin1(data.toBase64())}})};
    }

    void run(const QByteArray &data)
    {
        // Tout neuf à chaque fois : les mêmes données donnent la même chose
        const QString state = dir.filePath(QStringLiteral("etat-%1").arg(++runs));
        const QString shared = dir.filePath(QStringLiteral("partage-%1").arg(runs));
        put(shared + "/a.txt", "a");
        put(shared + "/sous/b.bin", QByteArray(FolderSync::BlockBytes + 5, 'b'));
        engine = std::make_unique<FolderSync::Engine>(state, QByteArray(32, 'k'), *this);
        engine->onConnected("M");
        engine->onMessage("M", hello());
        if (!engine->acceptOffer("M", FolderId, shared, FolderSync::FolderType::SendReceive))
            qFatal("dossiers : offre refusée");
        engine->requestHashes("M", FolderId, "c.txt", QByteArray(32, 'h'), 2, [](bool, const QList<QByteArray> &) {});
        engine->requestBlock("M", FolderId, "c.txt", 0, QByteArray(32, 'h'), [](bool, const QByteArray &) {});
        for (const QByteArray &line : data.split('\n')) {
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            if (o.value("pull").toBool())
                engine->pullNow(FolderId);
            else if (o.contains("bin"))
                engine->onBinary("M", quint8(o.value("bin").toInt()), QByteArray::fromBase64(o.value("d").toString().toLatin1()));
            else
                engine->onMessage("M", o);
        }
        // Ce qui a été pris de M est bien formé
        if (const FolderSync::Index *r = engine->remoteIndex(FolderId, "M"))
            for (const FolderSync::FileEntry &e : r->entries())
                if (FolderSync::checkPath(e.path) != e.path || !e.blocks.isEmpty())
                    qFatal("dossiers : entrée mal formée prise");
        const QStringList devices = engine->folder(FolderId)->devices; // pas le membre d'un temporaire
        for (const QString &d : devices)
            if (d != QLatin1String("M") && d != QLatin1String("N"))
                qFatal("dossiers : poste ajouté sans présentation acceptée");
        engine->onDisconnected("M");
        engine.reset();
        // Rien hors du dossier : pas d'autre entrée à côté, et le fichier d'à côté intact
        const QStringList beside = QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        for (const QString &name : beside)
            if (name != QLatin1String("dehors") && !name.startsWith(QLatin1String("etat-")) &&
                !name.startsWith(QLatin1String("partage-")))
                qFatal("dossiers : écrit hors du dossier");
        QFile kept(dir.filePath("dehors/garde.txt"));
        if (!kept.open(QIODevice::ReadOnly) || kept.readAll() != "garde" ||
            QDir(dir.filePath("dehors")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).size() != 1)
            qFatal("dossiers : écrit hors du dossier");
        QDir(state).removeRecursively();
        QDir(shared).removeRecursively();
    }
};

std::unique_ptr<FolderVictim> g_folders;
FolderVictim &folders()
{
    if (!g_folders)
        g_folders = std::make_unique<FolderVictim>();
    return *g_folders;
}

// ---------------------------------------------------------------- Table des cibles

struct Target
{
    std::function<QList<QByteArray>()> examples;
    std::function<void(const QByteArray &)> run;
    bool json = false; // une ligne par objet JSON
};

const std::map<QString, Target> &table()
{
    static const std::map<QString, Target> t{
        {"membre", {[] { return member().examples(); }, [](const QByteArray &d) { member().run(d); }, true}},
        {"trames",
         {[]() -> QList<QByteArray> {
              const QByteArray key = KeyExchange().publicKey();
              const QByteArray hello = compact({{"t", "hello"}, {"n", "M"}, {"o", OnionM}, {"v", Protocol::Version},
                                                {"k", Protocol::toB64(QByteArray(32, 'k'))},
                                                {"s", Protocol::toB64(QByteArray(64, 's'))}});
              const QByteArray start = frame("P2PCHAT1" + key) + frame(hello);
              return {QByteArray(1, '\0') + start, QByteArray(1, '\1') + start, QByteArray(1, '\2') + start,
                      QByteArray(1, '\0') + start + frame("{\"t\":\"ping\"}") + frame("\1binaire"),
                      QByteArray(1, '\2') + frame("P2PCHAT1" + key + PeerConnection::secretTag(QByteArray(32, 'q'), key))
                          + frame(hello)};
          },
          &runFrames}},
        {"codes",
         {[]() -> QList<QByteArray> {
              return {Invitation{QByteArray(32, 's'), OnionA, "Alice", QByteArray(32, 'k'), QString(64, 'a')}.toCode().toUtf8(),
                      Invitation{QByteArray(32, 's'), OnionA, "Alice", {}, {}}.toCode().toUtf8(),
                      DeviceLink::Code{QByteArray(32, 's'), OnionA, QByteArray(32, 'k')}.toCode().toUtf8()};
          },
          [](const QByteArray &d) {
              const QString text = QString::fromUtf8(d);
              if (const auto inv = Invitation::fromCode(text))
                  Invitation::fromCode(inv->toCode());
              DeviceLink::Code::looksLikeCode(text);
              if (const auto code = DeviceLink::Code::fromCode(text))
                  DeviceLink::Code::fromCode(code->toCode());
          }}},
        {"paquet",
         {[]() -> QList<QByteArray> {
              QByteArray manifest = compact({{"id", "essai"}, {"name", QJsonObject{{"fr", "Essai"}, {"en", "Test"}}},
                                             {"version", 1}, {"api", 1}, {"icon", "🎲"}, {"kind", "game"}});
              return {Apps::Package::pack(Apps::Package::filesOf(":/apps/mines"), QByteArray(32, 'p')),
                      Apps::Package::pack({{"manifest.json", manifest}, {"app.js", "var game = {}"},
                                           {"assets/a.txt", "a"}}, QByteArray(32, 'p'))};
          },
          [](const QByteArray &d) {
              QString error;
              if (const auto p = Apps::Package::fromArchive(d, &error))
                  p->announcement(Apps::Package::displayText(p->name, 20));
          }, true}},
        {"csv",
         {[]() -> QList<QByteArray> {
              const QString rows = "Name,Url,Login,Pwd,Note\r\nSite,https://a.fr,moi,\"a\"\"b\",\"x\r\ny\"\r\n";
              QByteArray utf16("\xff\xfe");
              for (const QChar c : rows)
                  utf16 += QByteArray(1, char(c.unicode() & 0xff)) + QByteArray(1, char(c.unicode() >> 8));
              return {rows.toUtf8(), utf16, "\xef\xbb\xbfname;login_uri;login_username;login_password\na;b;c;d\n"};
          },
          [](const QByteArray &d) {
              QString error;
              for (const Passwords::Entry &e : Passwords::parseCsv(d, &error))
                  Passwords::siteMatches(e.url, "https://exemple.fr/");
          }}},
        {"texte",
         {[]() -> QList<QByteArray> {
              return {"Bonjour @Alice et @tous : `code` ```\nbloc\n``` https://exemple.org/a?b=(c) www.b.fr 😀👨‍👩‍👧",
                      "@Al https://[::1]:80/ ``` ``", "https://user@Exemple.fr:8443/x"};
          },
          [](const QByteArray &d) {
              const QString s = QString::fromUtf8(d);
              const QStringList names{"Alice", "Al", "Jean Paul", QString::fromUtf8("Éloïse")};
              const auto inside = [&](int start, int length) {
                  if (start < 0 || length < 0 || start > s.size() || length > s.size() - start)
                      qFatal("portion hors du texte");
              };
              for (const Links::Span &l : Links::find(s))
                  inside(l.start, l.length);
              const Markup::Result m = Markup::parse(s);
              for (const Markup::Code &c : m.code)
                  inside(c.start, c.length);
              for (const auto &r : m.delimiters)
                  inside(r.first, r.second);
              for (const auto &r : Markup::emojiRuns(s))
                  inside(r.first, r.second);
              for (const Mentions::Span &m : Mentions::find(s, names))
                  inside(m.start, m.length);
              for (int at = 0; at <= qMin(int(s.size()), 50); ++at)
                  if (const auto token = Mentions::tokenAt(s, at)) {
                      int cursor = 0;
                      Mentions::complete(s, at, *token, names.first(), &cursor);
                  }
              Protocol::cleanNick(s);
              Passwords::siteHost(s);
              Passwords::siteMatches(s, "https://exemple.fr/");
              Passwords::siteMatches("exemple.fr", s);
          }}},
        {"image",
         {[]() -> QList<QByteArray> { return {picture("jpeg"), picture("png"), picture("bmp"), gif()}; },
          [](const QByteArray &d) {
              Attachment::isAnimated(d);
              Attachment::thumbnail(Attachment::decode(d));
              Avatar::decode(d);
          }}},
        {"console",
         {[]() -> QList<QByteArray> {
              const QString text = Protocol::toB64("\x1b[31mrouge\x1b[0m \x1b]0;titre\x07\x1b]8;;https://a.fr\x1b\\");
              return {compact({{"t", "term-data"}, {"o", 0}, {"d", text}}) + "\n"
                          + compact({{"t", "term-data"}, {"o", 500}, {"gap", true}}) + "\n"
                          + compact({{"t", "term-data"}, {"o", 500}, {"d", text}}),
                      compact({{"t", "term-resume"}, {"o", 0}}) + "\n" + compact({{"t", "term-resize"}, {"c", 80}, {"r", 24}}),
                      compact({{"t", "term-ctl"}, {"ctl", true}}) + "\n" + compact({{"t", "term-end"}})};
          },
          [](const QByteArray &d) { // jamais démarrée : ni fenêtre, ni shell
              for (const auto role : {TerminalSession::Guest, TerminalSession::Host}) {
                  TerminalSession session(role, "sid", OnionM, "Membre m", true);
                  for (const QByteArray &line : d.split('\n'))
                      session.handlePeerMessage(QJsonDocument::fromJson(line).object());
                  session.setLinkDown();
                  session.setLinkUp();
              }
          }, true}},
        {"historique",
         {[]() -> QList<QByteArray> {
              const QJsonObject m = Protocol::Message::create(QByteArray(32, 'i'), OnionM, "M", "texte", 1'800'000'000'000);
              return {History::toLine(m, true) + History::toLine(m, false, QByteArray(32, 'h'))};
          },
          [](const QByteArray &d) {
              int unreadable = 0;
              History::parse(d, 0, QByteArray(32, 'h'), &unreadable);
              History::Store store;
              for (const History::Row &r : History::parse(d, 0))
                  store.insert(Protocol::Message::id(r.msg), r.msg);
              History::inventory(store, 0);
              History::batches(store.values(), 0);
          }, true}},
        {"dossiers", {[] { return folders().examples(); }, [](const QByteArray &d) { folders().run(d); }, true}},
        {"navigateur",
         {[]() -> QList<QByteArray> {
              return {Passwords::BrowserHost::frame({{"t", "status"}, {"id", 1}})
                      + Passwords::BrowserHost::frame({{"t", "find"}, {"url", "https://a.fr"}})};
          },
          [](const QByteArray &d) {
              QByteArray rest = d;
              Passwords::BrowserHost::unframe(rest);
          }}},
    };
    return t;
}

// ---------------------------------------------------------------- Variantes

QJsonValue strange(std::mt19937 &r)
{
    static const QList<QJsonValue> values{
        QJsonValue(), true, false, 0, -1, 1, 2147483647.0, 2147483648.0, -2147483649.0, 4294967296.0, 9.3e18, -9.3e18,
        1e300, -1e300, 0.5, 1e-300, 8.64e15, 253402300800000.0, "", "~", "a", "-1", QString(64, '0'), QString(56, 'b') + ".onion",
        QString(1, QChar(0)), QString(QChar(0x202e)) + QChar(0x2066) + "x", QString(1, QChar(0xd800)), "<img src=x>", "../../x",
        QString(5000, 'x'), "AA", QJsonArray(), QJsonObject(), QJsonArray{QJsonArray{QJsonArray{}}}, QJsonArray{QJsonObject{}},
        QJsonObject{{"", QJsonValue()}}};
    return values.at(int(r() % uint(values.size())));
}

// Le même texte, un peu différent pour chaque n : une autre adresse bien formée, un autre identifiant
QString numbered(QString s, int n)
{
    for (int i = 0; i < 3 && i < s.size(); ++i, n /= 26)
        s[i] = QChar(ushort('a' + n % 26));
    return s;
}

// Liste poussée jusqu'aux bornes usuelles, avec des éléments distincts (des doublons sont écartés)
QJsonArray grown(QJsonArray a, std::mt19937 &r)
{
    static const int sizes[] = {2, 31, 32, 33, 64, 100, 128, 255, 256, 257, 300};
    const int size = sizes[r() % (sizeof sizes / sizeof *sizes)];
    const QJsonValue model = a.at(int(r() % uint(a.size())));
    for (int k = 0; a.size() < size; ++k)
        a.append(model.isString() ? QJsonValue(numbered(model.toString(), k)) : model);
    return a;
}

// Les listes du message, où qu'elles soient : compte (at < 0), ou pousse la at-ième
QJsonValue growNth(const QJsonValue &v, int &at, int &count, std::mt19937 &r)
{
    if (v.isArray() && !v.toArray().isEmpty()) {
        if (count++ == at)
            return grown(v.toArray(), r);
        QJsonArray a = v.toArray();
        for (int i = 0; i < a.size() && i < 50; ++i)
            if (a.at(i).isArray() || a.at(i).isObject())
                a[i] = growNth(a.at(i), at, count, r);
        return a;
    }
    if (v.isObject()) {
        QJsonObject o = v.toObject();
        for (const QString &key : o.keys())
            if (o.value(key).isArray() || o.value(key).isObject())
                o.insert(key, growNth(o.value(key), at, count, r));
        return o;
    }
    return v;
}

QJsonValue mutated(const QJsonValue &v, std::mt19937 &r, int depth = 0)
{
    if (depth > 0 && r() % 6 == 0)
        return strange(r);
    if (v.isObject() && !v.toObject().isEmpty()) {
        QJsonObject o = v.toObject();
        const QStringList keys = o.keys();
        const QString key = keys.at(int(r() % uint(keys.size()))), other = keys.at(int(r() % uint(keys.size())));
        const unsigned action = r() % 12;
        if (action == 0)
            o.remove(key);
        else if (action == 1)
            o.insert(key, o.value(other));
        else if (action == 2)
            o.insert(key, strange(r));
        else
            o.insert(key, mutated(o.value(key), r, depth + 1));
        return o;
    }
    if (v.isArray() && !v.toArray().isEmpty()) {
        QJsonArray a = v.toArray();
        const int i = int(r() % uint(a.size()));
        const unsigned action = r() % 10;
        if (action == 0)
            a.removeAt(i);
        else if (action == 1)
            a.append(a.at(i));
        else if (action == 2)
            a = grown(a, r);
        else
            a[i] = mutated(a.at(i), r, depth + 1);
        return a;
    }
    if (v.isString() && !v.toString().isEmpty()) {
        QString s = v.toString();
        const int i = int(r() % uint(s.size()));
        switch (r() % 5) {
        case 0: return s.left(i);
        case 1: return s + s;
        case 2: s[i] = QChar(ushort(r())); return s;
        case 3: s[i] = QChar(ushort('0' + r() % 75)); return s;
        default: return strange(r);
        }
    }
    if (v.isDouble() && r() % 2)
        return v.toDouble() + double(int(r() % 5)) - 2;
    return strange(r);
}

QByteArray mutatedBytes(QByteArray d, std::mt19937 &r)
{
    for (int n = 1 + int(r() % 4); n > 0; --n) {
        if (d.isEmpty()) {
            d.append(char(r()));
            continue;
        }
        const int i = int(r() % uint(d.size()));
        switch (r() % 6) {
        case 0: d[i] = char(r()); break;
        case 1: d[i] = char(d.at(i) ^ (1 << (r() % 8))); break;
        case 2: d.remove(i, 1 + int(r() % 16)); break;
        case 3: d.insert(i, char(r())); break;
        case 4: d.insert(i, d.mid(int(r() % uint(d.size())), 1 + int(r() % 64))); break;
        default: d[i] = "\0\xff\x7f\x80"[r() % 4]; break;
        }
    }
    return d;
}

} // namespace

QStringList Fuzz::targets()
{
    QStringList out;
    for (const auto &[name, target] : table())
        out << name;
    return out;
}

QList<QByteArray> Fuzz::examples(const QString &target)
{
    return table().at(target).examples();
}

void Fuzz::run(const QString &target, const QByteArray &data)
{
    table().at(target).run(data);
}

QByteArray Fuzz::mutate(const QString &target, const QByteArray &data, std::mt19937 &random)
{
    if (!table().at(target).json || random() % 10 == 0)
        return mutatedBytes(data, random);
    QList<QByteArray> lines = data.split('\n');
    if (random() % 6 == 0) { // une action de l'utilisateur, ou une ligne déplacée
        const int at = int(random() % uint(lines.size() + 1));
        if (random() % 3)
            lines.insert(at, "U" + QByteArray(1, char('A' + random() % 20)));
        else { // retirée d'abord : l'ordre d'évaluation des arguments n'est pas fixé
            const QByteArray moved = lines.takeAt(int(random() % uint(lines.size())));
            lines.insert(qMin(at, int(lines.size())), moved);
        }
        return lines.join('\n');
    }
    const int i = int(random() % uint(lines.size()));
    const QJsonDocument doc = QJsonDocument::fromJson(lines.at(i));
    if (!doc.isObject()) { // trame binaire, action
        lines[i] = mutatedBytes(lines.at(i), random);
        return lines.join('\n');
    }
    QJsonObject o = doc.object();
    int none = -1, lists = 0;
    if (random() % 6 == 0)
        growNth(o, none, lists, random);
    if (lists > 0) {
        int at = int(random() % uint(lists)), count = 0;
        lines[i] = compact(growNth(o, at, count, random).toObject());
        if (random() % 2)
            lines.insert(i + 1, "U" + QByteArray(1, char('A' + random() % 20)));
        return lines.join('\n');
    }
    for (int n = 1 + int(random() % 3); n > 0; --n)
        o = mutated(o, random).toObject();
    lines[i] = compact(o);
    if (random() % 8 == 0)
        lines.append(lines.at(int(random() % uint(lines.size()))));
    return lines.join('\n');
}

void Fuzz::setStateDir(const QString &dir)
{
    g_stateDir = dir;
}

void Fuzz::cleanup()
{
    g_member.reset();
    g_server.reset();
    g_folders.reset();
}
