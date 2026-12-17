#pragma once
#include "syncengine.h"

#include <QObject>

class GroupNode;
class GroupStore;

namespace FolderSync {

// Le transport des dossiers synchronisés entre nos postes liés : le groupe caché (cf. devicesync.h). Seuls nos
// postes, en version 22 au moins, y prennent part ; un poste présenté par un autre de nos postes est ajouté de
// lui-même au dossier (cf. Transport::mayIntroduce).
//
// À relier au moteur (attach) une fois celui-ci créé : il prend le transport à sa construction.
class NodeTransport : public QObject, public Transport
{
    Q_OBJECT

public:
    // ownDevice : l'adresse de ce poste (connue avant d'être en ligne : l'index d'un dossier y est lié)
    NodeTransport(GroupStore &identity, GroupNode &self, const QString &ownDevice, QObject *parent = nullptr);
    void attach(Engine &engine);

    QString ownDevice() const override;
    void send(const QString &device, const QJsonObject &message) override;
    void sendBinary(const QString &device, quint8 type, const QByteArray &payload) override;
    qint64 pendingBytes(const QString &device) const override;
    bool mayIntroduce(const QString &device) const override;

private:
    bool takesPart(const QString &device) const;
    void connectIfReady(const QString &device);

    GroupStore &m_identity;
    GroupNode &m_self;
    QString m_ownDevice;
    Engine *m_engine = nullptr;
    QSet<QString> m_connected;
};

} // namespace FolderSync
