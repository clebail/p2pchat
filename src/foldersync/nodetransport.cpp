#include "nodetransport.h"

#include "groupnode.h"
#include "groupstore.h"
#include "protocol.h"

namespace FolderSync {

constexpr int FolderSyncVersion = 22;

NodeTransport::NodeTransport(GroupStore &identity, GroupNode &self, const QString &ownDevice, QObject *parent)
    : QObject(parent), m_identity(identity), m_self(self), m_ownDevice(ownDevice)
{
}

void NodeTransport::attach(Engine &engine)
{
    m_engine = &engine;
    connect(&m_self, &GroupNode::peerReady, this, &NodeTransport::connectIfReady);
    connect(&m_self, &GroupNode::peerLost, this, [this](const QString &device) {
        if (m_connected.remove(device))
            m_engine->onDisconnected(device);
    });
    // Certificat arrivé après la connexion : c'est seulement maintenant un de nos postes
    connect(&m_self, &GroupNode::devicesChanged, this, [this] {
        for (const QString &device : m_self.connectedPeers())
            connectIfReady(device);
        for (const QString &device : QSet<QString>(m_connected)) // délié
            if (!takesPart(device)) {
                m_connected.remove(device);
                m_engine->onDisconnected(device);
            }
    });
    connect(&m_self, &GroupNode::selfMessage, this, [this](const QString &device, const QJsonObject &o) {
        if (m_connected.contains(device) && o.value("t").toString().startsWith(QLatin1String("self-fs-")))
            m_engine->onMessage(device, o);
    });
    connect(&m_self, &GroupNode::selfBinary, this, [this](const QString &device, quint8 type, const QByteArray &p) {
        if (m_connected.contains(device))
            m_engine->onBinary(device, type, p);
    });
    for (const QString &device : m_self.connectedPeers())
        connectIfReady(device);
}

bool NodeTransport::takesPart(const QString &device) const
{
    return m_identity.isMyDevice(device) && m_self.isConnected(device) &&
           m_self.peerVersion(device) >= FolderSyncVersion;
}

void NodeTransport::connectIfReady(const QString &device)
{
    if (!m_engine || m_connected.contains(device) || !takesPart(device))
        return;
    m_connected.insert(device);
    m_engine->onConnected(device);
}

QString NodeTransport::ownDevice() const
{
    return m_ownDevice;
}

void NodeTransport::send(const QString &device, const QJsonObject &message)
{
    m_self.sendTo(device, message);
}

void NodeTransport::sendBinary(const QString &device, quint8 type, const QByteArray &payload)
{
    m_self.sendBinaryTo(device, type, payload);
}

qint64 NodeTransport::pendingBytes(const QString &device) const
{
    return m_self.pendingBytes(device);
}

bool NodeTransport::mayIntroduce(const QString &device) const
{
    return m_identity.isMyDevice(device);
}

} // namespace FolderSync
