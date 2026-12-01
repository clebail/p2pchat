#include "hazerules.h"

#include <QStringList>

namespace Haze {

QString encodeResult(const QVector<int> &path, qint64 ms)
{
    QStringList cells;
    for (int c : path)
        cells << QString::number(c);
    return QString::number(ms) + ';' + cells.join(',');
}

bool decodeResult(const QString &payload, QVector<int> *path, qint64 *ms)
{
    const QStringList parts = payload.split(';');
    if (parts.size() != 2)
        return false;
    bool ok = false;
    *ms = parts[0].toLongLong(&ok);
    if (!ok)
        return false;
    path->clear();
    for (const QString &c : parts[1].split(',')) {
        path->append(c.toInt(&ok));
        if (!ok)
            return false;
    }
    return true;
}

std::any Rules::compute(const QDate &dayUtc) const
{
    return generate(seedFor(m_groupId, dayUtc));
}

void Rules::install(const QDate &dayUtc, const std::any &data)
{
    if (m_puzzles.size() > 2 * Daily::StreakDays)
        m_puzzles.clear(); // un mois de grilles au plus en mémoire
    m_puzzles.insert(dayUtc, std::any_cast<Puzzle>(data));
}

const Puzzle &Rules::puzzle(const QDate &dayUtc)
{
    if (!ready(dayUtc))
        install(dayUtc, compute(dayUtc));
    return m_puzzles[dayUtc];
}

std::optional<Daily::Score> Rules::check(const QDate &dayUtc, const QString &payload)
{
    QVector<int> path;
    qint64 ms = 0;
    if (!decodeResult(payload, &path, &ms) || !isSolution(puzzle(dayUtc), path))
        return std::nullopt;
    Daily::Score score;
    score.ms = ms;
    return score;
}

} // namespace Haze
