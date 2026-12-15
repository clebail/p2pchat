#pragma once
#include <QMetaType>
#include <QString>
#include <QStringView>

// Ce que voit un jeu de ses enregistrements (cf. gamerecord.h) : authentiques, rattachés à leur conversation, et
// leur auteur ramené à son joueur (une personne : postes liés, cf. GroupNode::playerOf). Logique pure : ni réseau,
// ni Qt au-delà des chaînes ; la table d'un jeu (cf. apptable.h) les fournit.
namespace Apps {

struct Event
{
    QString id;
    QString round;
    QString kind;
    QString payload;
    QString author; // adresse du poste (pour le nommer)
    QString player; // personne
    qint64 ts = 0;
};

// Identifiant d'une manche (une partie, un tournoi…), lié au poste qui la crée : "<nonce, 8 hexa><16 hexa de
// SHA-256(onion, nonce)>". La création publiée par un autre poste sous cet identifiant est à ignorer : sans cela,
// n'importe quel membre pourrait s'approprier la manche d'un autre (le go, cf. src/apps/packages/go).
constexpr int RoundIdLength = 24;
QString roundId(const QString &creatorOnion, const QString &nonce);
QString newRoundId(const QString &creatorOnion); // nonce tiré au hasard
bool createdBy(const QString &round, const QString &creatorOnion);

} // namespace Apps

Q_DECLARE_METATYPE(Apps::Event) // signaux (cf. Apps::Table::eventAdded), files d'attente comprises
