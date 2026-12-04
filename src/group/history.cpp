#include "history.h"

#include "crypto.h"
#include "protocol.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>

using Protocol::Message::timestamp;

namespace {

constexpr char SealedMark = '~'; // ligne chiffrée ; en clair, une ligne commence par « { »

QByteArray sealLine(const QByteArray &json, const QByteArray &key)
{
    const QByteArray sealed = Crypto::seal(key, json);
    return sealed.isEmpty() ? QByteArray() : SealedMark + sealed.toBase64();
}

} // namespace

QList<History::Row> History::parse(const QByteArray &contents, qint64 clearedBefore, const QByteArray &key,
                                   int *unreadable)
{
    QList<Row> rows;
    QSet<QString> ids;
    if (unreadable)
        *unreadable = 0;
    for (const QByteArray &raw : contents.split('\n')) {
        QByteArray line = raw;
        if (line.startsWith(SealedMark)) {
            QByteArray plain;
            if (key.isEmpty() || !Crypto::open(key, QByteArray::fromBase64(line.mid(1)), plain)) {
                if (unreadable)
                    ++*unreadable;
                continue;
            }
            line = plain;
        }
        const QJsonObject o = QJsonDocument::fromJson(line).object();
        if (o.isEmpty())
            continue;
        Row row;
        if (o.contains("from")) {
            row.ts = QDateTime::fromString(o["ts"].toString(), Qt::ISODate).toMSecsSinceEpoch();
            row.msg = QJsonObject{{"n", o["from"]}, {"x", o["text"]}, {"ts", double(row.ts)}};
            row.legacy = true;
        } else {
            const QString id = o["id"].toString();
            if (!id.isEmpty() && ids.contains(id))
                continue;
            ids.insert(id);
            row.msg = o;
            row.ts = timestamp(o);
        }
        if (row.ts < clearedBefore)
            continue;
        row.mine = o["mine"].toBool();
        rows.append(row);
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.ts < b.ts; });
    return rows;
}

QJsonObject History::stored(const QJsonObject &msg, bool mine)
{
    QJsonObject o = msg;
    o.remove("t");
    o["mine"] = mine;
    return o;
}

QByteArray History::toLine(const QJsonObject &msg, bool mine, const QByteArray &key)
{
    const QByteArray json = QJsonDocument(stored(msg, mine)).toJson(QJsonDocument::Compact);
    if (key.isEmpty())
        return json + '\n';
    const QByteArray sealed = sealLine(json, key);
    return sealed.isEmpty() ? QByteArray() : sealed + '\n'; // jamais en clair par erreur
}

QByteArray History::sealContents(const QByteArray &contents, const QByteArray &key)
{
    if (key.isEmpty())
        return {};
    QByteArray out;
    bool changed = false;
    for (const QByteArray &line : contents.split('\n')) {
        if (line.trimmed().isEmpty())
            continue;
        if (line.startsWith(SealedMark)) {
            out += line + '\n';
            continue;
        }
        const QByteArray sealed = sealLine(line, key);
        if (sealed.isEmpty())
            return {};
        out += sealed + '\n';
        changed = true;
    }
    return changed ? out : QByteArray();
}

qint64 History::syncCutoff(qint64 nowMs, qint64 clearedBefore)
{
    return qMax(nowMs - SyncWindowMs, clearedBefore);
}

qint64 History::cutoffFor(qint64 syncCutoff, qint64 firstSeen)
{
    return qMax(syncCutoff, firstSeen - NewMemberMarginMs);
}

QJsonArray History::inventory(const Store &store, qint64 cutoff, int max, Part part)
{
    // La date est celle que l'auteur déclare (jusqu'à un jour d'avance, cf. Protocol::Message::wellFormed) : triés
    // par date seulement, quelques milliers d'enregistrements datés du lendemain repousseraient tous les autres hors
    // de l'inventaire, et chacun nous les renverrait à chaque fois. Les auteurs ont donc chacun leur tour (le plus
    // récent de chacun, puis le suivant…) : qui inonde ou date dans le futur ne repousse que les siens.
    QHash<QString, QList<QPair<qint64, QString>>> byAuthor;
    for (auto it = store.cbegin(); it != store.cend(); ++it) {
        const qint64 ts = timestamp(it.value());
        if (ts >= cutoff && (!part || part(it.value())))
            byAuthor[it.value().value(QLatin1String("a")).toString()].append({ts, it.key()});
    }
    QList<QList<QPair<qint64, QString>>> authors;
    for (auto &list : byAuthor) {
        std::sort(list.begin(), list.end(), std::greater<>());
        authors.append(std::move(list));
    }
    QJsonArray ids;
    qsizetype bytes = 0; // la trame doit rester sous sa taille maximale (256 Ko)
    for (int round = 0; ids.size() < max; ++round) {
        QList<QPair<qint64, QString>> picked; // le round-ième de chaque auteur, du plus récent au plus ancien
        for (const auto &list : std::as_const(authors))
            if (round < list.size())
                picked.append(list[round]);
        if (picked.isEmpty())
            break;
        std::sort(picked.begin(), picked.end(), std::greater<>());
        for (const auto &[ts, id] : std::as_const(picked)) {
            bytes += id.size() + 3;
            if (ids.size() >= max || bytes > MaxInventoryBytes)
                return ids;
            ids.append(id);
        }
    }
    return ids;
}

QList<QJsonObject> History::missing(const Store &store, const QJsonArray &theirIds, Part part)
{
    QSet<QString> theirs;
    for (const QJsonValue &v : theirIds)
        theirs.insert(v.toString());
    QList<QJsonObject> result;
    for (auto it = store.cbegin(); it != store.cend(); ++it)
        if (!theirs.contains(it.key()) && (!part || part(it.value())))
            result.append(it.value());
    return result;
}

QList<QJsonArray> History::batches(QList<QJsonObject> messages, qint64 cutoff, int maxBytes)
{
    messages.erase(std::remove_if(messages.begin(), messages.end(),
                                  [cutoff](const QJsonObject &m) { return timestamp(m) < cutoff; }),
                   messages.end());
    std::sort(messages.begin(), messages.end(),
              [](const QJsonObject &a, const QJsonObject &b) { return timestamp(a) < timestamp(b); });

    QList<QJsonArray> result;
    QJsonArray batch;
    qsizetype bytes = 0;
    for (QJsonObject m : std::as_const(messages)) {
        m.remove("mine");
        const qsizetype size = QJsonDocument(m).toJson(QJsonDocument::Compact).size();
        if (!batch.isEmpty() && bytes + size > maxBytes) {
            result.append(batch);
            batch = QJsonArray();
            bytes = 0;
        }
        batch.append(m);
        bytes += size;
    }
    if (!batch.isEmpty())
        result.append(batch);
    return result;
}
