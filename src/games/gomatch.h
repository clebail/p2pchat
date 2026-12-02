#pragma once
#include "go.h"

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

// Parties de go d'une conversation, reconstituées à partir des enregistrements de jeu (cf. gamerecord.h) :
// "gm":"go", "rd" : identifiant de la partie (tiré par celui qui défie, lié à son poste : cf. roundId), "k" et "d" :
//   challenge  "<taille>;<b|w : couleur de celui qui défie>;<délai par coup, en jours>;<joueur défié>"
//   accept     "" (du joueur défié : la partie commence)
//   decline    "" (du joueur défié, ou de celui qui défie pour retirer son défi, tant qu'il n'est pas accepté)
//   move       "<numéro>;<id du coup précédent, vide pour le premier>;<intersection : C7, pass>"
//   resign     "<id du dernier coup vu, vide avant le premier>"
//   dead       "<id de la seconde passe>;<pierres mortes : C3,D4…>" (proposition de décompte)
//   agree      "<id d'une proposition de l'adversaire>" (décompte accepté : la partie est finie)
//   resume     "<id de la seconde passe>" (désaccord : on reprend, l'adversaire de celui qui a passé en dernier
//              joue)
//   timeout    "<id du dernier coup>" (l'adversaire n'a pas joué dans le délai : victoire), ou au décompte
//              "<id de notre proposition>" (restée sans réponse dans le délai : elle vaut accord)
// Un joueur est une personne (postes liés : cf. GroupNode::playerOf) ; les enregistrements des autres sont ignorés.
//
// Pas de serveur pour fixer l'ordre : chaque coup cite le précédent, ce qui forme un arbre. La partie retenue est la
// plus longue suite de coups légaux, chacun joué par la bonne couleur ; à longueur égale, celle dont le premier coup
// qui diffère a le plus petit identifiant. Un joueur qui publie deux coups différents au même moment (deux postes,
// ou en trichant) ne peut donc pas réécrire la partie : dès que l'adversaire a répondu à l'un, l'autre reste en
// arrière. Tout le monde, joueurs et spectateurs, arrive à la même partie avec les mêmes enregistrements.
//
// Deux passes de suite : décompte. Chacun peut proposer les pierres mortes (des pierres sur le goban, une liste par
// proposition) ; l'adversaire en accepte une, et la partie est finie, comptée par zones (cf. Game::score). Ou l'un
// des deux reprend la partie : les coups suivants citent la seconde passe (une passe dont le décompte a été accepté
// ne se reprend plus).
// Délai par coup (choisi au défi) : compté depuis le coup précédent (ou l'acceptation, ou la reprise). Passé ce délai,
// celui qui attend peut réclamer la victoire, tant qu'il n'a pas lui-même rejoué : un coup arrivé en retard ne
// l'en empêche pas, un coup arrivé à temps si. Au décompte, une proposition sans réponse (ni contre-proposition, ni
// reprise) dans le délai vaut accord. Les heures sont celles que déclarent les postes : invérifiables, comme le
// chrono des jeux du jour.
// Fin de partie (abandon, temps dépassé, décompte accepté) : celle qui cite le coup le plus ancien de la partie
// retenue l'emporte (à égalité, le plus petit identifiant) ; les coups suivants sont ignorés.
namespace Go {

constexpr char GameName[] = "go";
constexpr int MaxMoves = 1000; // au-delà, une partie n'est pas sérieuse : coups ignorés
constexpr int DefaultMoveDays = 3;
constexpr qint64 DayMs = 24LL * 3600 * 1000;

namespace Kind {
constexpr char Challenge[] = "challenge", Accept[] = "accept", Decline[] = "decline", Move[] = "move",
               Resign[] = "resign", Dead[] = "dead", Agree[] = "agree", Resume[] = "resume", Timeout[] = "timeout";
// Tournois (cf. gotournament.h)
constexpr char Tournament[] = "tournament", Join[] = "join", Leave[] = "leave", Start[] = "start",
               Cancel[] = "cancel";
}

// Identifiant d'une partie ou d'un tournoi, lié au poste qui le crée : "<nonce, 8 hexa><16 hexa de SHA-256(onion,
// nonce)>". Un défi (ou un tournoi) publié par un autre poste sous cet identifiant est ignoré : sans cela, n'importe
// quel membre pourrait s'approprier la partie d'un autre en publiant un défi au plus petit identifiant.
constexpr int RoundIdLength = 24;
QString roundId(const QString &creatorOnion, const QString &nonce);
QString newRoundId(const QString &creatorOnion); // nonce tiré au hasard
bool createdBy(const QString &round, const QString &creatorOnion);

bool allowedSize(int size);     // 9, 13 ou 19
bool allowedMoveDays(int days); // 1, 3 ou 7

QString encodeChallenge(int size, Stone challengerColor, const QString &opponent, int moveDays = DefaultMoveDays);
bool decodeChallenge(const QString &payload, int *size, Stone *challengerColor, QString *opponent,
                     int *moveDays = nullptr);
QString encodeMove(int number, const QString &previousId, int size, int point);
bool decodeMove(const QString &payload, int size, int *number, QString *previousId, int *point);
QString encodeDead(const QString &passId, int size, const QSet<int> &dead);
bool decodeDead(const QString &payload, int size, QString *passId, QSet<int> *dead);

// Un enregistrement "go" authentique, son auteur ramené à son joueur
struct Record
{
    QString id;
    QString round;
    QString kind;
    QString payload;
    QString author; // adresse du poste (pour le nommer)
    QString player; // personne
    qint64 ts = 0;
};

// Une partie sans défi : celles d'un tournoi, créées d'office à son lancement (cf. gotournament.h)
struct Setup
{
    QString black, white;
    int size = DefaultSize;
    int moveDays = DefaultMoveDays;
    qint64 startedAt = 0;
    QString tournamentId;
};

struct Match
{
    enum class Status { Proposed, Declined, Playing, Counting, Finished };
    enum class End { None, Resign, Timeout, Count };
    struct Proposal // décompte proposé pour la position actuelle
    {
        QString id, player;
        QSet<int> dead;
        qint64 ts = 0;
    };

    QString id;
    QString challengeId;  // vide pour une partie de tournoi
    QString tournamentId; // celui dont elle fait partie
    qint64 created = 0;  // le défi
    qint64 updated = 0;  // dernier enregistrement retenu
    QString challenger, opponent; // joueurs
    QString black, white;
    QHash<QString, QString> authorOf; // joueur -> une adresse de ses postes (le dernier enregistrement)
    int moveDays = DefaultMoveDays;
    qint64 waitingSince = 0; // Playing : début du délai du coup à jouer
    Status status = Status::Proposed;
    Game game{DefaultSize};
    QStringList moveIds;      // coups retenus, dans l'ordre
    QList<qint64> moveTimes;  // quand chacun a été joué
    QList<Proposal> proposals; // Counting : les propositions, de la plus ancienne à la plus récente
    End end = End::None;       // Finished : comment
    QString endId;             // l'enregistrement qui l'a finie (abandon, temps dépassé, accord)
    Stone loser = Stone::Empty; // abandon, temps dépassé
    QSet<int> dead;            // décompte accepté
    Game::Score score;         // décompte accepté

    // La dernière proposition d'un joueur (nullptr : aucune)
    const Proposal *latestProposal(const QString &player) const;

    Stone colorOf(const QString &player) const;
    QString playerOf(Stone color) const { return color == Stone::Black ? black : color == Stone::White ? white : QString(); }
    QString toMove() const { return status == Status::Playing ? playerOf(game.toPlay()) : QString(); }
    QString lastMoveId() const { return moveIds.isEmpty() ? QString() : moveIds.last(); }
    Stone winner() const; // Finished seulement : l'adversaire du perdant (abandon, temps), ou le décompte
    qint64 deadline() const { return status == Status::Playing ? waitingSince + moveDays * DayMs : 0; }
    // Ce que player peut citer pour réclamer au temps à nowMs (cf. Kind::Timeout) ; faux s'il ne le peut pas
    bool timeoutClaim(const QString &player, qint64 nowMs, QString *cite) const;
};

// Toutes les parties, les plus récemment actives d'abord
QList<Match> matches(const QList<Record> &records);
// Une partie (status Proposed et id vide si inconnue)
Match match(const QList<Record> &records, const QString &id);

} // namespace Go
