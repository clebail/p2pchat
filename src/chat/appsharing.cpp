#include "appsharing.h"

#include "apptable.h"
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

namespace {

const QString Request = QStringLiteral("request"), Offer = QStringLiteral("offer");

bool isVersion(const QString &text)
{
    static const QRegularExpression form(QStringLiteral("^[0-9a-f]{16}$"));
    return form.match(text).hasMatch();
}

bool isFileId(const QString &text)
{
    static const QRegularExpression form(QStringLiteral("^[0-9a-f]{64}$"));
    return form.match(text).hasMatch();
}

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
        emit changed();
    });
    // Un enregistrement d'une autre app : peut-être une que nous n'avons pas
    connect(&node, &GroupNode::gameRecordAdded, this, [this](const QJsonObject &record) {
        if (Apps::game(record) != QLatin1String(Apps::Package::PlatformId))
            emit changed();
    });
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
            m_installed.insert(p.id, p.fingerprint.left(TagLength));
    scheduleAnswers(); // des demandes restées sans réponse que nous savons servir désormais
    emit changed();
}

bool AppSharing::installedVersion(const QString &app, const QString &version) const
{
    return m_installed.value(app) == version;
}

QString AppSharing::offeredFile(const QString &app, const QString &version) const
{
    for (const Apps::Event &e : m_table->events()) {
        if (e.kind != Offer || e.round != app)
            continue;
        const QStringList parts = e.payload.split(QLatin1Char(';'));
        if (parts.size() == 2 && parts[0] == version && isFileId(parts[1]))
            return parts[1];
    }
    return {};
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
    // Les enregistrements des apps installées citent leur version (cf. packageapp.h) ; les intégrées, rien
    static const QRegularExpression cited(QStringLiteral("^([0-9a-f]{16}):"));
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
        const QRegularExpressionMatch m = cited.match(Apps::payload(r));
        const QString player = m_node.playerOf(r.value(QStringLiteral("a")).toString());
        if (!m.hasMatch() || player == me)
            continue;
        const QString version = m.captured(1);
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
    for (Missing &m : out) {
        m.fileId = offeredFile(m.app, m.version);
        for (const Apps::Event &e : m_table->events())
            if (e.kind == Request && e.round == m.app && e.payload == m.version && e.player == me)
                m.requested = true;
    }
    std::sort(out.begin(), out.end(), [&latest](const Missing &a, const Missing &b) {
        return latest.value(a.app) > latest.value(b.app) || (latest.value(a.app) == latest.value(b.app) && a.app < b.app);
    });
    return out;
}

bool AppSharing::request(const QString &app, const QString &version)
{
    if (!isVersion(version) || app.isEmpty())
        return false;
    return m_table->publish(app, Request, version);
}

bool AppSharing::offer(const QString &app, const QString &version, const QString &fileId)
{
    if (!isVersion(version) || !isFileId(fileId))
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
    emit changed();
}

void AppSharing::onRequest(const QString &app, const QString &version)
{
    const QString key = keyOf(app, version);
    if (!isVersion(version) || !installedVersion(app, version) || m_scheduled.contains(key)
        || !offeredFile(app, version).isEmpty())
        return;
    m_scheduled.insert(key);
    const int delay = int(QRandomGenerator::global()->bounded(m_minDelay, m_maxDelay + 1));
    QTimer::singleShot(delay, this, [this, app, version, key] {
        // Toujours à nous de répondre ? Personne d'autre ne l'a fait, et nous l'avons toujours
        if (!m_scheduled.contains(key) || !offeredFile(app, version).isEmpty() || !installedVersion(app, version)) {
            m_scheduled.remove(key);
            return;
        }
        m_scheduled.remove(key);
        answer(app, version);
    });
}

void AppSharing::answer(const QString &app, const QString &version)
{
    const File file = m_fileSource ? m_fileSource(app) : File{};
    QFile f(file.path);
    if (file.path.isEmpty() || !f.open(QIODevice::ReadOnly))
        return;
    // Le fichier joint a pour identifiant le SHA-256 de son contenu (cf. Files::FileInfo::id) : l'offre le cite
    const QString fileId = QString::fromLatin1(QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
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
