#pragma once
#include <QList>
#include <QObject>
#include <QPointer>

class GroupNode;
namespace DeviceLink {
class Host;
}
class PeerConnection;
class QTcpServer;

// Écoute locale unique (127.0.0.1, jointe par le service onion), partagée par toutes les conversations.
// Une connexion entrante est confiée à la conversation dont elle présente le secret (cf. PeerConnection :
// étiquettes de secret, ou hello déchiffré), avant notre hello.
//
// Les connexions qui n'ont pas encore dit quelle conversation elles visent ne prouvent rien : n'importe qui
// connaissant l'adresse onion peut en ouvrir. Elles sont bornées (MaxPending), doivent se présenter vite
// (PendingTimeoutMs : un appelant légitime envoie sa clé dès la connexion établie) et, la borne atteinte, la plus
// ancienne cède sa place : quelques connexions muettes ne ferment pas la porte aux membres.
class Switchboard : public QObject
{
    Q_OBJECT
public:
    static constexpr int MaxPending = 16;          // entrantes dont la conversation n'est pas encore connue
    static constexpr int PendingTimeoutMs = 15000; // délai pour la présenter (Tor compris)

    explicit Switchboard(QObject *parent = nullptr);
    ~Switchboard() override;

    bool listen(QString *error = nullptr); // port libre
    quint16 port() const;

    void add(GroupNode *node);
    void remove(GroupNode *node);
    // Liaison d'un poste en cours (cf. devicelink.h) : ses connexions lui sont confiées ; nullptr : aucune
    void setLinkHost(DeviceLink::Host *host);
    void setPendingTimeout(int ms) { m_pendingTimeoutMs = ms; } // tests
    int pendingCount() const { return int(m_pending.size()); }

private:
    void onNewConnection();

    QTcpServer *m_server;
    QList<QPointer<GroupNode>> m_nodes;
    QList<PeerConnection *> m_pending; // de la plus ancienne à la plus récente
    QPointer<DeviceLink::Host> m_linkHost;
    int m_pendingTimeoutMs = PendingTimeoutMs;
};
