#include "versionvector.h"

#include <QJsonValue>

#include <limits>

namespace FolderSync {

void Version::bump(const QString &device, quint64 nowSeconds)
{
    quint64 &c = m_counters[device];
    c = qMax(c == std::numeric_limits<quint64>::max() ? c : c + 1, nowSeconds);
}

Version Version::merged(const Version &other) const
{
    Version out = *this;
    for (auto it = other.m_counters.cbegin(); it != other.m_counters.cend(); ++it) {
        quint64 &c = out.m_counters[it.key()];
        c = qMax(c, it.value());
    }
    return out;
}

Version::Order Version::compare(const Version &other) const
{
    bool ahead = false, behind = false;
    for (auto it = m_counters.cbegin(); it != m_counters.cend(); ++it) {
        const quint64 theirs = other.counter(it.key());
        ahead |= it.value() > theirs;
        behind |= it.value() < theirs;
    }
    for (auto it = other.m_counters.cbegin(); it != other.m_counters.cend(); ++it)
        behind |= !m_counters.contains(it.key()) && it.value() > 0;
    if (ahead && behind)
        return Concurrent;
    if (ahead)
        return Newer;
    if (behind)
        return Older;
    return Equal;
}

QJsonObject Version::toJson() const
{
    QJsonObject o;
    for (auto it = m_counters.cbegin(); it != m_counters.cend(); ++it)
        o.insert(it.key(), QString::number(it.value()));
    return o;
}

std::optional<Version> Version::fromJson(const QJsonValue &value)
{
    if (!value.isObject())
        return std::nullopt;
    const QJsonObject o = value.toObject();
    if (o.size() > MaxVersionDevices)
        return std::nullopt;
    Version v;
    for (auto it = o.constBegin(); it != o.constEnd(); ++it) {
        if (it.key().isEmpty() || it.key().size() > MaxDeviceIdLength || !it.value().isString())
            return std::nullopt;
        bool ok = false;
        const quint64 c = it.value().toString().toULongLong(&ok);
        if (!ok || c == 0)
            return std::nullopt;
        v.m_counters.insert(it.key(), c);
    }
    return v;
}

} // namespace FolderSync
