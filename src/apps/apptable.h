#pragma once
#include "appevent.h"

#include <QList>
#include <QObject>

class GroupNode;
class GroupStore;
class QJsonObject;

namespace Apps {

// La table d'un jeu dans une conversation (cf. APP_PLATFORM.md, « Three layers ») : ce que le jeu voit de ses
// enregistrements, et tout ce qu'il ne doit pas refaire lui-même.
//   - événements : ses enregistrements authentiques (cf. gamerecord.h), l'auteur ramené à son joueur ; la liste est
//     tenue à jour une fois par changement de ce jeu (nouveaux enregistrements : ajoutés à la suite ; historique
//     effacé, postes liés ou déliés : refaite), pas à chaque lecture, et revision() change avec elle (pour les caches
//     construits dessus) ;
//   - manches : un identifiant lié à ce poste (cf. Apps::roundId) ;
//   - publication : un enregistrement signé, relayé, synchronisé ; false sans réseau ;
//   - état local : des valeurs gardées sur ce poste d'un lancement à l'autre (jamais publiées).
class Table : public QObject
{
    Q_OBJECT
public:
    Table(GroupNode &node, GroupStore &store, const QString &game, QObject *parent = nullptr);

    QString game() const { return m_game; }
    QString me() const;                            // notre joueur
    QString playerOf(const QString &onion) const;  // celui d'un poste (cf. GroupNode::playerOf)
    const QList<Event> &events() const;            // dans l'ordre d'arrivée
    quint64 revision() const;                      // change quand events() change

    QString newRound() const; // vide tant que ce poste n'a pas d'adresse
    // timestampMs : quand l'action a eu lieu (publiée plus tard, hors réseau) ; 0 : maintenant
    bool publish(const QString &round, const QString &kind, const QString &payload = {}, qint64 timestampMs = 0);

    QByteArray localState(const QString &key) const; // cf. GroupStore::gameState, sous le nom du jeu
    void setLocalState(const QString &key, const QByteArray &value);

signals:
    void eventAdded(const Apps::Event &event, bool mine); // chargé, reçu ou publié
    void playersChanged(); // postes liés ou déliés : les joueurs des événements ont pu changer

private:
    Event eventOf(const QJsonObject &record) const;

    GroupNode &m_node;
    GroupStore &m_store;
    QString m_game;
    quint64 m_players = 0; // changements de postes
    mutable QList<Event> m_events;
    mutable quint64 m_builtFor = ~0ULL, m_builtForPlayers = ~0ULL; // révisions (nœud, postes) de m_events
    mutable quint64 m_revision = 0;
};

} // namespace Apps
