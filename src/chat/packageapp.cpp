#include "packageapp.h"
#include "protocol.h"

#include "apptable.h"
#include "script.h"

#include <QDebug>
#include <QLocale>
#include <QTimer>

#include <utility>

namespace {

QJsonObject eventJson(const Apps::Event &e)
{
    return {{"id", e.id},         {"round", e.round},   {"kind", e.kind}, {"payload", e.payload},
            {"author", e.author}, {"player", e.player}, {"ts", double(e.ts)}};
}

} // namespace

PackageApp::PackageApp(Apps::Table &table, Apps::Package package, Hooks hooks, QObject *parent)
    : PackageHost(parent), m_table(table), m_package(std::move(package)), m_hooks(std::move(hooks)),
      m_script(std::make_unique<Apps::Script>())
{
    m_prefix = m_package.recordPrefix();
    if (!m_script->load(m_package.source)) {
        qWarning().noquote() << "[jeux]" << m_package.id << ":" << m_script->error();
        m_script.reset(); // la fenêtre ne s'ouvre pas (cf. loaded)
    }
    connect(&table, &Apps::Table::eventAdded, this, [this](Apps::Event e) {
        if (!own(&e)) {
            m_valid = false; // le compte des autres versions change
            notifyChanged();
            return;
        }
        if (m_pending.isEmpty())
            QTimer::singleShot(0, this, &PackageApp::announcePending);
        m_pending << eventJson(e);
    });
    connect(&table, &Apps::Table::playersChanged, this, &PackageApp::notifyChanged);
}

void PackageApp::notifyChanged()
{
    // Un rattrapage apporte des centaines d'enregistrements : chaque changed coûte un rebuild à chaque fenêtre
    if (std::exchange(m_changeQueued, true))
        return;
    QTimer::singleShot(0, this, [this] {
        m_changeQueued = false;
        emit changed();
    });
}

PackageApp::~PackageApp() = default;

bool PackageApp::hosts(const Apps::Package &package)
{
    return package.kind == QLatin1String("free") || package.kind == QLatin1String("match");
}

bool PackageApp::own(Apps::Event *event) const
{
    return Apps::Package::stripPrefix(m_prefix, &event->payload);
}

int PackageApp::otherVersions() const
{
    state();
    return m_otherVersions;
}

QString PackageApp::menuText() const
{
    const QJsonObject s = state();
    if (!m_script || !m_script->has(QStringLiteral("menu")))
        return {};
    m_script->setContext(baseContext(), m_package.assets);
    const std::optional<QJsonValue> r = noted(QStringLiteral("menu"), m_script->call(QStringLiteral("menu"), {s}));
    return r && r->isString() ? r->toString().left(80) : QString();
}

std::optional<QJsonValue> PackageApp::noted(const QString &function, std::optional<QJsonValue> r) const
{
    if (!r) {
        m_errorIn = function;
        m_error = m_script->error();
        qWarning().noquote() << "[jeux]" << m_package.id << ":" << function << ":" << m_error;
    } else if (m_errorIn == function) {
        m_errorIn.clear();
        m_error.clear();
    }
    return r;
}

QString PackageApp::notice() const
{
    const int n = otherVersions(); // l'état d'abord : son erreur éventuelle
    QStringList lines;
    if (!m_errorIn.isEmpty())
        lines << tr("L'app est en erreur (%1) : %2").arg(m_errorIn, Apps::Package::displayText(m_error, 300));
    // Deux phrases : en français, le texte source s'affiche tel quel (pas de « (s) »)
    if (n == 1)
        lines << tr("Une manche d'une autre version de cette app ne s'affiche pas ici.");
    else if (n > 1)
        lines << tr("%1 manches d'une autre version de cette app ne s'affichent pas ici.").arg(n);
    return lines.join(QLatin1Char('\n'));
}

QJsonObject PackageApp::baseContext() const
{
    // Les noms : nous, les autres membres, et les joueurs des événements (partis depuis, peut-être)
    const QString me = m_table.me();
    QJsonObject names;
    for (const auto &[player, nick] : m_hooks.members ? m_hooks.members() : QList<QPair<QString, QString>>())
        names.insert(player, nick);
    for (const Apps::Event &e : m_table.events())
        if (!e.player.isEmpty() && !names.contains(e.player) && m_hooks.nick)
            names.insert(e.player, m_hooks.nick(e.author));
    names.insert(me, tr("vous"));
    return {{"me", me}, {"now", double(m_hooks.now ? m_hooks.now() : QDateTime::currentMSecsSinceEpoch())}, {"names", names},
            {"lang", Apps::Package::uiLanguage()}, {"otherVersions", m_otherVersions}};
}

QJsonObject PackageApp::state() const
{
    if (m_valid && m_revision == m_table.revision())
        return m_state;
    m_revision = m_table.revision();
    m_valid = true;
    m_state = {};
    QJsonArray events;
    QSet<QString> others;
    for (Apps::Event e : m_table.events()) {
        if (own(&e))
            events << eventJson(e);
        else
            others.insert(e.round);
    }
    m_otherVersions = int(others.size());
    if (!m_script)
        return m_state;
    m_script->setContext(baseContext(), m_package.assets);
    const std::optional<QJsonValue> r = noted(
        QStringLiteral("rebuild"),
        m_script->call(QStringLiteral("rebuild"), QJsonArray{QJsonValue(events)}, RebuildBudgetMs));
    if (r)
        m_state = r->toObject(); // sinon vide : la page le montre comme elle peut, la remarque dit pourquoi
    return m_state;
}

QJsonObject PackageApp::context() const
{
    QJsonObject ctx = baseContext();
    QJsonArray members;
    for (const auto &[player, nick] : m_hooks.members ? m_hooks.members() : QList<QPair<QString, QString>>())
        members << QJsonObject{{"player", player}, {"name", nick}};
    ctx.insert("members", members);
    ctx.insert("round", m_table.newRound());
    return ctx;
}

QString PackageApp::act(const QJsonObject &request)
{
    const QJsonObject s = state();
    if (!m_script)
        return {};
    m_script->setContext(baseContext(), m_package.assets);
    const std::optional<QJsonValue> r = noted(QStringLiteral("action"),
                                               m_script->call(QStringLiteral("action"), {s, request}));
    if (!r || !r->isObject()) {
        if (!r)
            notifyChanged(); // la remarque a changé
        return {};
    }
    const QJsonObject record = r->toObject();
    const QString round = record.value("round").toString();
    return m_table.publish(round, record.value("kind").toString(), m_prefix + record.value("payload").toString())
               ? round
               : QString();
}

QString PackageApp::progress() const
{
    return QString::fromUtf8(m_table.localState(QStringLiteral("Progress")));
}

void PackageApp::setProgress(const QString &progress)
{
    m_table.setLocalState(QStringLiteral("Progress"), progress.toUtf8());
}

void PackageApp::announcePending()
{
    const QList<QJsonObject> pending = std::exchange(m_pending, {});
    if (pending.isEmpty())
        return;
    const QJsonObject s = state();
    if (m_script && m_hooks.announce) {
        m_script->setContext(baseContext(), m_package.assets);
        for (const QJsonObject &event : pending) {
            if (m_announced.contains(event.value("id").toString()))
                continue;
            const std::optional<QJsonValue> lines =
                noted(QStringLiteral("announce"), m_script->call(QStringLiteral("announce"), {s, event}));
            for (const QJsonValue &v : lines.value_or(QJsonArray()).toArray()) {
                const QJsonObject line = v.toObject();
                const QString key = line.value("key").toString(), text = line.value("text").toString();
                if (key.isEmpty() || text.isEmpty() || m_announced.contains(key))
                    continue;
                m_announced.insert(key);
                m_hooks.announce(m_package.announcement(text),
                                 QDateTime::fromMSecsSinceEpoch(Protocol::jsonInteger(line.value("ts"))));
            }
        }
    }
    notifyChanged();
}
