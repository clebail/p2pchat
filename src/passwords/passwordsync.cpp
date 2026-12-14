#include "passwordsync.h"

#include "groupnode.h"
#include "groupstore.h"
#include "passwordstore.h"

#include <QJsonObject>

namespace Passwords {

Sync::Sync(Store &store, GroupStore &identity, GroupNode &self, QObject *parent)
    : QObject(parent), m_store(store), m_identity(&identity), m_node(self), m_have("self-pw-have"), m_batch("self-pw")
{
    connect(&m_node, &GroupNode::selfMessage, this, &Sync::onMessage);
    // Un poste lié (ou délié) : la clé du coffre est remise à qui y a droit (ou changée), nos postes reçoivent
    // l'inventaire
    connect(&m_node, &GroupNode::devicesChanged, this, [this] {
        m_store.maintain();
        for (const QString &onion : m_node.connectedPeers())
            if (isPeer(onion))
                sendInventory(onion);
    });
    connect(&m_node, &GroupNode::peerReady, this, [this](const QString &onion) {
        if (isPeer(onion))
            sendInventory(onion);
    });
    connect(&m_store, &Store::published, this, [this](const QJsonObject &batch) { sendToPeers(batch); });
}

Sync::Sync(Store &store, GroupNode &conversation, QObject *parent)
    : QObject(parent), m_store(store), m_node(conversation), m_have("pw-have"), m_batch("pw-batch")
{
    connect(&m_node, &GroupNode::passwordMessage, this, &Sync::onMessage);
    connect(&m_node, &GroupNode::peerReady, this, [this](const QString &onion) { sendInventory(onion); });
    // Un membre arrivé reçoit la clé (s'il a annoncé la sienne) ; parti ou exclu, la clé change
    const auto rightsChanged = [this] { m_store.maintain(); };
    connect(&m_node, &GroupNode::memberAdded, this, rightsChanged);
    connect(&m_node, &GroupNode::memberLeft, this, rightsChanged);
    connect(&m_node, &GroupNode::memberExcluded, this, rightsChanged);
    connect(&m_store, &Store::published, this, [this](const QJsonObject &batch) { sendToPeers(batch); });
}

bool Sync::isPeer(const QString &onion) const
{
    return m_identity ? m_identity->isMyDevice(onion) : true; // une conversation : ses membres connectés
}

QStringList Sync::vaults() const
{
    if (m_identity)
        return {}; // nos postes : tout ce que nous partageons
    const QString vault = m_node.groupId();
    return vault.isEmpty() ? QStringList{QString()} : QStringList{vault}; // pas encore de groupe : rien
}

void Sync::sendInventory(const QString &onion)
{
    const QStringList scope = vaults();
    if (scope == QStringList{QString()})
        return;
    for (const QJsonObject &inventory : m_store.inventory(scope))
        m_node.sendTo(onion, {{"t", m_have}, {"inv", inventory}});
}

void Sync::onMessage(const QString &onion, const QJsonObject &o)
{
    const QString type = o.value("t").toString();
    const QStringList scope = vaults();
    if (!isPeer(onion) || scope == QStringList{QString()})
        return;
    if (type == m_have) {
        const QJsonObject inventory = o.value("inv").toObject();
        const QString vault = inventory.value("v").toString();
        if (!vault.isEmpty() && !scope.isEmpty() && !scope.contains(vault))
            return; // un autre coffre que celui de cette conversation
        for (const QJsonObject &batch : m_store.answer(inventory, onion)) {
            const QJsonObject visible = m_store.visibleTo(batch, onion, scope);
            if (!visible.isEmpty())
                m_node.sendTo(onion, {{"t", m_batch}, {"b", visible}});
        }
    } else if (type == m_batch) {
        QJsonObject fresh;
        if (m_store.merge(o.value("b").toObject(), &fresh))
            sendToPeers(fresh, onion); // nos autres pairs (une chaîne de postes converge ainsi)
    }
}

void Sync::sendToPeers(const QJsonObject &batch, const QString &except)
{
    const QStringList scope = vaults();
    if (scope == QStringList{QString()})
        return;
    for (const QString &onion : m_node.connectedPeers()) {
        if (onion == except || !isPeer(onion))
            continue;
        const QJsonObject visible = m_store.visibleTo(batch, onion, scope);
        if (!visible.isEmpty())
            m_node.sendTo(onion, {{"t", m_batch}, {"b", visible}});
    }
}

} // namespace Passwords
