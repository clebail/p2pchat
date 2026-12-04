#include "dailyboard.h"

#include "scriptrules.h"

#include <QDateTime>

#include <algorithm>

namespace Daily {

QString roundOf(const QDate &dayUtc)
{
    return dayUtc.toString(Qt::ISODate);
}

QDate todayUtc(qint64 nowMs)
{
    return QDateTime::fromMSecsSinceEpoch(nowMs).toUTC().date(); // toUTC : ni Qt::UTC ni QTimeZone (Qt 5 et 6)
}

Board::Board(std::unique_ptr<Apps::ScriptRules> rules) : m_rules(std::move(rules)) {}

Board::~Board() = default;

void Board::add(const Apps::Event &event)
{
    if (event.kind != QLatin1String(ResultKind))
        return;
    const QDate day = QDate::fromString(event.round, Qt::ISODate);
    if (day.isValid())
        m_records[day] << event;
}

void Board::clear()
{
    m_records.clear();
    m_checked.clear();
}

QList<QDate> Board::neededDays(const QDate &todayUtc) const
{
    QList<QDate> days{todayUtc};
    for (auto it = m_records.cbegin(); it != m_records.cend(); ++it)
        if (it.key() < todayUtc && it.key() >= todayUtc.addDays(-StreakDays))
            days << it.key();
    return days;
}

std::optional<Score> Board::valid(const Apps::Event &event)
{
    const QDate day = QDate::fromString(event.round, Qt::ISODate);
    // Publié le jour même (UTC) : la partie d'un jour se joue ce jour-là
    if (!day.isValid() || todayUtc(event.ts) != day)
        return std::nullopt;
    const auto known = m_checked.constFind(event.id);
    if (known != m_checked.cend())
        return *known;
    const std::optional<Score> s = score(day, event.payload);
    m_checked.insert(event.id, s);
    return s;
}

std::optional<Score> Board::score(const QDate &dayUtc, const QString &payload)
{
    std::optional<Score> s = m_rules->check(dayUtc, payload);
    if (s && (s->ms <= 0 || s->ms > MaxResultMs))
        s.reset();
    return s;
}

QList<Result> Board::results(const QDate &dayUtc, const PlayerOf &playerOf)
{
    auto better = [](const Result &a, const Result &b) {
        if (a.score.solved != b.score.solved)
            return a.score.solved;
        if (a.score.rank != b.score.rank)
            return a.score.rank < b.score.rank;
        return a.score.ms != b.score.ms ? a.score.ms < b.score.ms : a.id < b.id;
    };
    QHash<QString, Result> best; // joueur -> meilleur résultat
    for (const Apps::Event &e : m_records.value(dayUtc)) {
        const std::optional<Score> score = valid(e);
        if (!score)
            continue;
        Result res;
        res.author = e.author;
        res.player = playerOf(res.author); // à jour, même si les postes ont été liés depuis
        res.score = *score;
        res.ts = e.ts;
        res.id = e.id;
        const auto it = best.constFind(res.player);
        if (it == best.cend() || better(res, *it))
            best.insert(res.player, res);
    }
    QList<Result> out = best.values();
    std::sort(out.begin(), out.end(), better);
    return out;
}

int Board::streak(const QDate &todayUtc, int players, const PlayerOf &playerOf)
{
    const int need = needed(qMax(1, players));
    auto won = [&](const QDate &day) {
        const QList<Result> all = results(day, playerOf);
        return std::count_if(all.cbegin(), all.cend(), [](const Result &r) { return r.score.solved; }) >= need;
    };
    QDate day = won(todayUtc) ? todayUtc : todayUtc.addDays(-1);
    int n = 0;
    while (n < StreakDays && won(day)) {
        ++n;
        day = day.addDays(-1);
    }
    return n;
}

} // namespace Daily
