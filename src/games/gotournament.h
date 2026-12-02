#pragma once
#include "gomatch.h"

// Tournois de go d'une conversation : tous contre tous entre les inscrits. Enregistrements (cf. gomatch.h), "rd" :
// identifiant du tournoi (tiré par celui qui l'organise, lié à son poste : cf. Go::roundId) :
//   tournament  "<taille>;<délai par coup, en jours>;<nom>" (l'organisateur, inscrit d'office)
//   join, leave ""  (avant le lancement : pour que l'organisateur sache qui veut jouer)
//   start       "<joueur>,<joueur>,…" (l'organisateur : la liste fait foi, l'ordre d'arrivée des inscriptions
//               n'étant pas le même pour tous ; de MinPlayers à MaxPlayers joueurs, chacun inscrit au moins une fois
//               ou l'organisateur)
//   cancel      "" (l'organisateur, tant qu'il n'est pas lancé ; un lancement l'emporte sur une annulation croisée)
// Au lancement, chaque paire de joueurs a sa partie, "<tournoi>:<i>:<j>" (indices dans la liste, i < j) : noirs pour
// le premier si i + j est pair, pour le second sinon ; elle commence aussitôt (pas de défi à accepter), avec les
// règles de gomatch.h (délai, décompte…). Classement : 1 point par victoire.
namespace Go {

constexpr int MinPlayers = 3, MaxPlayers = 10; // 10 joueurs : 45 parties
constexpr int MaxNameLength = 60;

QString encodeTournament(int size, int moveDays, const QString &name);
bool decodeTournament(const QString &payload, int *size, int *moveDays, QString *name);
QString tournamentMatchId(const QString &tournamentId, int first, int second);

struct Tournament
{
    enum class Status { Open, Cancelled, Running, Finished };
    struct Standing
    {
        QString player;
        int points = 0, played = 0, losses = 0;
    };

    QString id;
    QString organizer;
    QString name;
    int size = DefaultSize;
    int moveDays = DefaultMoveDays;
    qint64 created = 0, started = 0, finished = 0;
    Status status = Status::Open;
    QStringList entrants; // Open : inscrits (l'organisateur d'abord, puis dans l'ordre des inscriptions)
    QStringList players;  // lancé : la liste figée
    QStringList matchIds; // lancé : ses parties
    QList<Standing> standings; // lancé : du premier au dernier
    QStringList winners;  // Finished : ex æquo compris
    QHash<QString, QString> authorOf; // joueur -> une adresse de ses postes (pour le nommer)
};

// Les parties à créer d'office : id -> réglages
QHash<QString, Setup> tournamentSetups(const QList<Record> &records);
// Tous les tournois, les plus récents d'abord ; avec leurs parties (cf. matches) pour le classement
QList<Tournament> tournaments(const QList<Record> &records);
QList<Tournament> tournaments(const QList<Record> &records, const QList<Match> &matches);
Tournament tournament(const QList<Record> &records, const QString &id); // id vide si inconnu

} // namespace Go
