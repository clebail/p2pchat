#include "apptable.h"

#include "gamerecord.h"
#include "groupnode.h"
#include "groupstore.h"
#include "protocol.h"

namespace Apps {

Table::Table(GroupNode &node, GroupStore &store, const QString &game, QObject *parent)
    : QObject(parent), m_node(node), m_store(store), m_game(game)
{
    qRegisterMetaType<Apps::Event>();
    connect(&node, &GroupNode::gameRecordAdded, this, [this](const QJsonObject &record, bool mine) {
        if (Apps::game(record) == m_game)
            emit eventAdded(eventOf(record), mine);
    });
    for (auto signal : {&GroupNode::devicesChanged, &GroupNode::unlinked})
        connect(&node, signal, this, [this] {
            ++m_players;
            emit playersChanged();
        });
}

Event Table::eventOf(const QJsonObject &record) const
{
    const QString author = record.value("a").toString();
    return Event{Protocol::Message::id(record), Apps::round(record), Apps::kind(record), Apps::payload(record),
                 author, m_node.playerOf(author), Protocol::Message::timestamp(record)};
}

QString Table::me() const
{
    return m_node.ownPlayer();
}

QString Table::playerOf(const QString &onion) const
{
    return m_node.playerOf(onion);
}

const QList<Event> &Table::events() const
{
    // Refaite quand les enregistrements de ce jeu changent (historique effacé compris) ou les postes liés ; s'il n'y a
    // que des nouveaux à la suite, seulement ceux-là (un rattrapage de N enregistrements ne coûte pas N²)
    if (m_builtFor != m_node.gamesRevision(m_game) || m_builtForPlayers != m_players) {
        const QList<QJsonObject> records = m_node.gameRecords(m_game);
        const qsizetype known = m_events.size();
        const bool follows = m_builtForPlayers == m_players && records.size() >= known
                             && (known == 0 || Protocol::Message::id(records[known - 1]) == m_events.constLast().id);
        if (!follows)
            m_events.clear();
        for (qsizetype i = m_events.size(); i < records.size(); ++i)
            m_events << eventOf(records[i]);
        m_builtFor = m_node.gamesRevision(m_game);
        m_builtForPlayers = m_players;
        ++m_revision;
    }
    return m_events;
}

quint64 Table::revision() const
{
    events();
    return m_revision;
}

QString Table::newRound() const
{
    return m_node.ownOnion().isEmpty() ? QString() : newRoundId(m_node.ownOnion());
}

bool Table::publish(const QString &round, const QString &kind, const QString &payload, qint64 timestampMs)
{
    return !m_node.sendGameRecord(m_game, round, kind, payload, timestampMs).isEmpty();
}

QByteArray Table::localState(const QString &key) const
{
    return m_store.gameState(m_game + key);
}

void Table::setLocalState(const QString &key, const QByteArray &value)
{
    m_store.setGameState(m_game + key, value);
}

} // namespace Apps
