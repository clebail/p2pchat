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

// Nombre d'un contenu publié : un « - » facultatif puis des chiffres ASCII (18 au plus), rien d'autre. Jamais
// QString::toInt pour ce qui vient d'un autre poste : Qt 5 accepte des espaces Unicode autour (et « − »), Qt 6 non,
// mais ignore ce qui suit un caractère nul ; les postes Windows (Qt 5) et les autres ne seraient plus d'accord.
qint64 parseNumber(QStringView text, bool *ok);
int parseInt(QStringView text, bool *ok); // dans les bornes d'un int

} // namespace Apps

Q_DECLARE_METATYPE(Apps::Event) // signaux (cf. Apps::Table::eventAdded), files d'attente comprises
