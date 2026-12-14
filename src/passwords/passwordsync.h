#pragma once
#include <QObject>
#include <QStringList>

class GroupNode;
class GroupStore;

namespace Passwords {

class Store;

// Les coffres (cf. passwordstore.h) échangés par un groupe, ignorés des versions qui ne connaissent pas ces messages :
//   - nos postes liés, par leur groupe caché (cf. devicesync.h) : tous nos coffres, messages réservés à nos postes
//     (« self- », cf. GroupNode::selfMessage) :
//       {"t":"self-pw-have", "inv": inventaire}  envoyé à chaque connexion d'un de nos postes
//       {"t":"self-pw", "b": lot}                 ce qui lui manque, et ce qui change ici ou vient d'arriver
//   - une conversation : son coffre partagé (identifiant : celui du groupe), entre ses membres
//     (GroupNode::passwordMessage), "pw-have" et "pw-batch" de la même façon.
// Chacun ne reçoit que ce qu'il peut lire (Store::visibleTo) ; rien n'est lisible en route ni chez qui garde le coffre
// verrouillé : les entrées restent chiffrées.
class Sync : public QObject
{
    Q_OBJECT

public:
    // Nos postes liés
    Sync(Store &store, GroupStore &identity, GroupNode &self, QObject *parent = nullptr);
    // Une conversation : son coffre partagé
    Sync(Store &store, GroupNode &conversation, QObject *parent = nullptr);

private:
    bool isPeer(const QString &onion) const;
    QStringList vaults() const; // ceux de ce groupe (vide : tous)
    void sendInventory(const QString &onion);
    void onMessage(const QString &onion, const QJsonObject &o);
    void sendToPeers(const QJsonObject &batch, const QString &except = {});

    Store &m_store;
    GroupStore *m_identity = nullptr; // nos postes liés seulement
    GroupNode &m_node;
    QString m_have, m_batch;          // types des messages
};

} // namespace Passwords
