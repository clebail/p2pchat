#include "scriptrules.h"


namespace Apps {

ScriptRules::ScriptRules(Package package, const QString &groupId)
    : m_package(std::move(package)), m_groupId(groupId)
{
}

ScriptRules::~ScriptRules() = default;

QJsonObject ScriptRules::context() const
{
    return {{QStringLiteral("seed"), m_groupId}, {QStringLiteral("lang"), Package::uiLanguage()}};
}

void ScriptRules::prepare(Script &script) const
{
    script.setContext(context(), m_package.assets);
}

QJsonValue ScriptRules::compute(const QDate &dayUtc, Stop *stop, QString *error) const
{
    Script script; // ce fil-ci : un moteur à lui
    script.setStop(stop);
    std::optional<QJsonValue> data;
    if (script.load(m_package.source)) {
        prepare(script);
        data = script.call(QStringLiteral("day"), {Daily::roundOf(dayUtc)}, DayBudgetMs);
    }
    if (error)
        *error = !data ? script.error() : data->isNull() ? QStringLiteral("day n'a rien rendu") : QString();
    return data.value_or(QJsonValue());
}

void ScriptRules::install(const QDate &dayUtc, const QJsonValue &data, const QString &error)
{
    m_days.insert(dayUtc, data);
    if (data.isNull())
        m_dayErrors.insert(dayUtc, error.isEmpty() ? QStringLiteral("day n'a rien rendu") : error);
    else
        m_dayErrors.remove(dayUtc);
}

Script *ScriptRules::script()
{
    if (!m_script) {
        m_script = std::make_unique<Script>();
        m_broken = !m_script->load(m_package.source);
        if (m_broken)
            m_error = m_script->error();
        else
            prepare(*m_script);
    }
    return m_broken ? nullptr : m_script.get();
}

QJsonValue ScriptRules::dayData(const QDate &dayUtc)
{
    if (!ready(dayUtc)) { // ici, sans attendre : le moteur du fil de l'interface
        Script *s = script();
        const std::optional<QJsonValue> data =
            s ? s->call(QStringLiteral("day"), {Daily::roundOf(dayUtc)}, DayBudgetMs) : std::nullopt;
        if (!data && s)
            m_error = s->error();
        install(dayUtc, data.value_or(QJsonValue()), data ? QString() : m_error);
    }
    return m_days.value(dayUtc);
}

std::optional<QJsonValue> ScriptRules::call(const QString &function, const QJsonArray &args)
{
    Script *s = script();
    if (!s || !s->has(function))
        return std::nullopt;
    std::optional<QJsonValue> r = s->call(function, args);
    if (!r)
        m_error = s->error();
    return r;
}

std::optional<Daily::Score> ScriptRules::check(const QDate &dayUtc, const QString &payload)
{
    Script *s = script();
    if (!s)
        return std::nullopt;
    const QJsonValue data = dayData(dayUtc);
    if (data.isNull())
        return std::nullopt; // jeu en échec ce jour-là : aucun résultat ne compte
    const std::optional<QJsonValue> r = s->call(QStringLiteral("check"), {data, payload});
    if (!r) {
        m_error = s->error();
        return std::nullopt;
    }
    if (!r->isObject())
        return std::nullopt;
    const QJsonObject o = r->toObject();
    const QJsonValue solved = o.value(QStringLiteral("solved")), rank = o.value(QStringLiteral("rank")),
                     ms = o.value(QStringLiteral("ms"));
    if (!solved.isBool() || !rank.isDouble() || !ms.isDouble())
        return std::nullopt;
    Daily::Score score;
    score.solved = solved.toBool();
    score.rank = rank.toInt();
    // Au-delà de 2^53, un nombre JavaScript n'est plus exact : chrono refusé (cf. Daily::MaxResultMs)
    score.ms = qAbs(ms.toDouble()) < 9e15 ? qint64(ms.toDouble()) : -1;
    return score;
}

} // namespace Apps
