#include "dailyboard.h"

#include "gamerecord.h"
#include "protocol.h"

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

void Board::add(const QJsonObject &record)
{
    if (Games::game(record) != game() || Games::kind(record) != QLatin1String(ResultKind))
        return;
    const QDate day = QDate::fromString(Games::round(record), Qt::ISODate);
    if (day.isValid())
        m_records[day] << record;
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

std::optional<Score> Board::valid(const QJsonObject &record)
{
    const QDate day = QDate::fromString(Games::round(record), Qt::ISODate);
    // Publié le jour même (UTC) : la partie d'un jour se joue ce jour-là
    if (!day.isValid() || todayUtc(Protocol::Message::timestamp(record)) != day)
        return std::nullopt;
    const QString id = Protocol::Message::id(record);
    const auto known = m_checked.constFind(id);
    if (known != m_checked.cend())
        return *known;
    std::optional<Score> score = m_rules->check(day, Games::payload(record));
    if (score && (score->ms <= 0 || score->ms > MaxResultMs))
        score.reset();
    m_checked.insert(id, score);
    return score;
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
    for (const QJsonObject &r : m_records.value(dayUtc)) {
        const std::optional<Score> score = valid(r);
        if (!score)
            continue;
        Result res;
        res.author = r.value("a").toString();
        res.player = playerOf(res.author);
        res.score = *score;
        res.ts = Protocol::Message::timestamp(r);
        res.id = Protocol::Message::id(r);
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
