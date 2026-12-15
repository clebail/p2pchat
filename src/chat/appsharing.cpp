#include "appsharing.h"

#include "apptable.h"
#include "filestore.h"
#include "gamerecord.h"
#include "groupnode.h"
#include "protocol.h"

#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace {

const QString Request = QStringLiteral("request"), Offer = QStringLiteral("offer");

QString keyOf(const QString &app, const QString &version)
{
    return app + QLatin1Char(':') + version;
}

} // namespace

AppSharing::AppSharing(GroupNode &node, GroupStore &store, QObject *parent)
    : QObject(parent), m_node(node), m_store(store),
      m_table(std::make_unique<Apps::Table>(node, store, QString::fromLatin1(Apps::Package::PlatformId)))
{
    connect(m_table.get(), &Apps::Table::eventAdded, this, [this](const Apps::Event &e, bool mine) {
        if (e.kind == Request && !mine && e.player != m_table->me())
            onRequest(e.round, e.payload);
        notifyChanged();
    });
    connect(m_table.get(), &Apps::Table::playersChanged, this, [this] {
        ++m_settings;
        notifyChanged();
    });
    // Un enregistrement d'une autre app : peut-être une que nous n'avons pas
    connect(&node, &GroupNode::gameRecordAdded, this, [this](const QJsonObject &record) {
        if (Apps::game(record) != QLatin1String(Apps::Package::PlatformId))
            notifyChanged();
    });
    connect(&node, &GroupNode::historyCleared, this, &AppSharing::notifyChanged);
    // Le fichier d'une offre arrive (pas chaque morceau de chaque fichier de la conversation)
    connect(&node, &GroupNode::fileChanged, this, [this](const QString &fileId) {
        if (offered(fileId))
            notifyChanged();
    });
}

void AppSharing::notifyChanged()
{
    // Un rattrapage apporte des centaines d'enregistrements : un seul changed pour tous
    if (std::exchange(m_changeQueued, true))
        return;
    QTimer::singleShot(0, this, [this] {
        m_changeQueued = false;
        emit changed();
    });
}

bool AppSharing::offered(const QString &fileId) const
{
    for (const Apps::Event &e : m_table->events())
        if (e.kind == Offer && e.payload.endsWith(fileId))
            return true;
    return false;
}

AppSharing::~AppSharing() = default;

void AppSharing::setAnswerDelay(int minMs, int maxMs)
{
    m_minDelay = minMs;
    m_maxDelay = std::max(minMs, maxMs);
}

void AppSharing::setInstalled(const QList<Apps::Package> &packages)
{
    m_installed.clear();
    for (const Apps::Package &p : packages)
        if (!p.fingerprint.isEmpty())
            m_installed.insert(p.id, p.versionTag());
    ++m_settings;
    scheduleAnswers(); // des demandes restées sans réponse que nous savons servir désormais
    notifyChanged();
}

bool AppSharing::installedVersion(const QString &app, const QString &version) const
{
    return m_installed.value(app) == version;
}

QStringList AppSharing::offers(const QString &app, const QString &version) const
{
    QStringList out;
    for (const Apps::Event &e : m_table->events()) {
        if (e.kind != Offer || e.round != app)
            continue;
        const QStringList parts = e.payload.split(QLatin1Char(';'));
        if (parts.size() == 2 && parts[0] == version && Protocol::isHexDigest(parts[1]) && !out.contains(parts[1]))
            out << parts[1];
    }
    return out;
}

QByteArray AppSharing::receivedArchive(GroupNode &node, const QString &fileId)
{
    std::optional<Files::FileInfo> info = node.announcedFile(fileId);
    if (!info)
        info = node.files().info(fileId);
    if (!info || info->size > Apps::Package::MaxArchiveBytes || !node.files().has(fileId))
        return {};
    QByteArray bytes;
    for (int i = 0; i < info->chunkCount(); ++i)
        bytes += node.files().readChunk(fileId, i);
    return bytes.size() <= Apps::Package::MaxArchiveBytes ? bytes : QByteArray();
}

const std::optional<Apps::Package> &AppSharing::packageOf(const QString &fileId) const
{
    auto it = m_packages.find(fileId);
    if (it == m_packages.end()) // arrivé : son contenu ne changera plus, vérifié une fois (SHA-256, Ed25519)
        it = m_packages.insert(fileId, Apps::Package::fromArchive(receivedArchive(m_node, fileId)));
    return *it;
}

bool AppSharing::verified(const QString &fileId, const QString &app, const QString &version) const
{
    const std::optional<Apps::Package> &p = packageOf(fileId);
    return p && p->id == app && p->versionTag() == version;
}

QString AppSharing::offeredFile(const QString &app, const QString &version) const
{
    QString downloading, announced;
    for (const QString &fileId : offers(app, version)) {
        const std::optional<Files::FileInfo> info = m_node.announcedFile(fileId);
        if (!info && !m_node.files().has(fileId)) {
            if (announced.isEmpty())
                announced = fileId; // son message n'est pas (encore) arrivé
        } else if (info && info->size > Apps::Package::MaxArchiveBytes) {
            continue; // pas un paquet : jamais téléchargé
        } else if (m_node.files().has(fileId)) {
            if (verified(fileId, app, version))
                return fileId;
        } else if (downloading.isEmpty()) {
            downloading = fileId;
        }
    }
    return !downloading.isEmpty() ? downloading : announced;
}

QByteArray AppSharing::offeredArchive(const QString &app, const QString &version) const
{
    const QString fileId = offeredFile(app, version);
    return !fileId.isEmpty() && m_node.files().has(fileId) ? receivedArchive(m_node, fileId) : QByteArray();
}

QList<QByteArray> AppSharing::otherAuthors(const Apps::Package &package) const
{
    QList<QByteArray> out;
    if (package.fingerprint.isEmpty())
        return out;
    for (const QString &fileId : offers(package.id, package.versionTag())) {
        if (!m_node.files().has(fileId))
            continue; // pas arrivé : son auteur n'est pas encore connu
        const std::optional<Apps::Package> &p = packageOf(fileId);
        if (p && p->fingerprint == package.fingerprint && p->author != package.author && !out.contains(p->author))
            out << p->author;
    }
    return out;
}

bool AppSharing::usedHere(const QString &app, const QString &version) const
{
    const QString me = m_table->me(), cited = version + QLatin1Char(':');
    for (const QJsonObject &r : m_node.gameRecords(app))
        if (Apps::payload(r).startsWith(cited) && m_node.playerOf(r.value(QStringLiteral("a")).toString()) == me)
            return true;
    return false;
}

QSet<QString> AppSharing::dismissed() const
{
    QSet<QString> out;
    for (const QJsonValue &v : QJsonDocument::fromJson(m_table->localState(QStringLiteral("Dismissed"))).array())
        out.insert(v.toString());
    return out;
}

QList<AppSharing::Missing> AppSharing::missing() const
{
    const QString me = m_table->me();
    if (!m_scan.valid || m_scan.revision != m_node.gamesRevision() || m_scan.settings != m_settings
        || m_scan.me != me) {
        m_scan = {m_node.gamesRevision(), m_settings, me, true, {}};
        m_scan.apps = scanMissing();
    }
    QList<Missing> out = m_scan.apps;
    for (Missing &m : out) {
        m.fileId = offeredFile(m.app, m.version);
        for (const Apps::Event &e : m_table->events())
            if (e.kind == Request && e.round == m.app && e.payload == m.version && e.player == me)
                m.requested = true;
    }
    return out;
}

AppSharing::Bar AppSharing::bar() const
{
    Bar b;
    const QList<Missing> all = missing();
    if (all.isEmpty())
        return b;
    const Missing &m = all.first();
    b.app = m.app;
    b.version = m.version;
    b.players = m.players;
    // offeredFile ne rend un fichier arrivé que vérifié : c'est ce paquet-là
    if (!m.fileId.isEmpty() && m_node.files().has(m.fileId)) {
        const std::optional<Apps::Package> &p = packageOf(m.fileId);
        b.state = Bar::Ready;
        if (p)
            b.name = p->icon.isEmpty() ? p->name : p->icon + QLatin1Char(' ') + p->name;
    } else {
        b.state = !m.fileId.isEmpty() ? Bar::Arriving : m.requested ? Bar::Requested : Bar::Ask;
    }
    return b;
}

QList<AppSharing::Missing> AppSharing::scanMissing() const
{
    // Les enregistrements des apps installées citent leur version (cf. packageapp.h) ; les intégrées, rien
    const QStringList reserved = Apps::Package::reservedIds();
    const QString me = m_table->me();
    const QSet<QString> ignored = dismissed();
    QHash<QString, Missing> found; // app -> sa version la plus récente
    QHash<QString, qint64> latest;
    for (const QJsonObject &r : m_node.gameRecords()) {
        const QString app = Apps::game(r);
        // Pas un identifiant de paquet : aucune app à demander (et rien d'autre à afficher que ce qu'un membre a écrit)
        if (!Apps::Package::isId(app) || reserved.contains(app) || m_installed.contains(app))
            continue;
        const QString version = Apps::Package::citedVersion(Apps::payload(r));
        const QString player = m_node.playerOf(r.value(QStringLiteral("a")).toString());
        if (version.isEmpty() || player == me)
            continue;
        const qint64 ts = Protocol::Message::timestamp(r);
        if (ignored.contains(keyOf(app, version)))
            continue;
        if (!found.contains(app) || ts >= latest.value(app)) {
            if (found.value(app).version != version)
                found[app] = Missing{app, version, {}, {}, false};
            latest[app] = ts;
        }
        if (found[app].version == version) {
            QStringList &players = found[app].players;
            players.removeAll(player);
            players.prepend(player);
        }
    }
    QList<Missing> out = found.values();
    std::sort(out.begin(), out.end(), [&latest](const Missing &a, const Missing &b) {
        return latest.value(a.app) > latest.value(b.app) || (latest.value(a.app) == latest.value(b.app) && a.app < b.app);
    });
    return out;
}

bool AppSharing::request(const QString &app, const QString &version)
{
    if (!Apps::Package::isVersionTag(version) || app.isEmpty())
        return false;
    return m_table->publish(app, Request, version);
}

bool AppSharing::offer(const QString &app, const QString &version, const QString &fileId)
{
    if (!Apps::Package::isVersionTag(version) || !Protocol::isHexDigest(fileId))
        return false;
    m_scheduled.remove(keyOf(app, version));
    return m_table->publish(app, Offer, version + QLatin1Char(';') + fileId);
}

void AppSharing::dismiss(const QString &app, const QString &version)
{
    QJsonArray list = QJsonDocument::fromJson(m_table->localState(QStringLiteral("Dismissed"))).array();
    list.append(keyOf(app, version));
    while (list.size() > 100) // quelques-unes suffisent : les plus anciennes s'oublient
        list.removeFirst();
    m_table->setLocalState(QStringLiteral("Dismissed"), QJsonDocument(list).toJson(QJsonDocument::Compact));
    ++m_settings;
    notifyChanged();
}

void AppSharing::onRequest(const QString &app, const QString &version)
{
    // Seulement une app dont nous nous sommes déjà servis ici : une demande ne fait pas dire ce que ce poste a installé
    const QString key = keyOf(app, version);
    if (!Apps::Package::isVersionTag(version) || !installedVersion(app, version) || m_scheduled.contains(key) || !usedHere(app, version))
        return;
    // Déjà servie : notre offre, ou un fichier arrivé et vérifié (sans lire ni joindre le nôtre pour s'en assurer)
    const QString me = m_table->me(), offered = offeredFile(app, version);
    if (!offered.isEmpty() && m_node.files().has(offered))
        return;
    for (const Apps::Event &e : m_table->events())
        if (e.kind == Offer && e.round == app && e.player == me && e.payload.startsWith(version + QLatin1Char(';')))
            return;
    m_scheduled.insert(key);
    const int delay = int(QRandomGenerator::global()->bounded(m_minDelay, m_maxDelay + 1));
    QTimer::singleShot(delay, this, [this, app, version, key] {
        // Toujours à nous de répondre ? Nous l'avons toujours (answer vérifie que personne n'a offert notre fichier)
        if (m_scheduled.remove(key) && installedVersion(app, version))
            answer(app, version);
    });
}

void AppSharing::answer(const QString &app, const QString &version)
{
    const File file = m_fileSource ? m_fileSource(app) : File{};
    QFile f(file.path);
    if (file.path.isEmpty() || !f.open(QIODevice::ReadOnly))
        return;
    // Le fichier joint a pour identifiant le SHA-256 de son contenu (cf. Files::FileInfo::id) : l'offre le cite. Déjà
    // offert (par un autre membre qui l'a, ou par nous) : rien à faire ; une autre offre, peut-être fausse, ne compte
    // pas, sauf un fichier arrivé et vérifié
    const QString fileId = QString::fromLatin1(QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
    const QString offered = offeredFile(app, version);
    if (offers(app, version).contains(fileId) || (!offered.isEmpty() && m_node.files().has(offered)))
        return;
    if (m_node.sendFile(file.path, file.caption).isEmpty())
        return; // pas de réseau : à la prochaine demande, ou au prochain lancement
    offer(app, version, fileId);
}

void AppSharing::scheduleAnswers()
{
    const QString me = m_table->me();
    for (const Apps::Event &e : m_table->events())
        if (e.kind == Request && e.player != me)
            onRequest(e.round, e.payload);
}
