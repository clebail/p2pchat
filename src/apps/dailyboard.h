#pragma once
#include "appevent.h"

#include <QDate>
#include <QHash>
#include <QList>
#include <QMap>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

namespace Apps {
class ScriptRules;
}

// Jeux du jour (Haze, Lettro…) : une partie par jour (UTC), la même pour tous les membres d'une conversation, tirée de
// la date et de l'identifiant de la conversation. Chacun publie son résultat (enregistrement de jeu, cf.
// gamerecord.h) ; chacun vérifie ceux des autres avec les règles du jeu (Apps::ScriptRules), les classe, et suit la
// série collective : les jours consécutifs où au moins la moitié des joueurs a réussi.
//
// Résultat : {"gm":<jeu>, "rd":"2026-12-01" (jour UTC), "k":"result", "d":<contenu propre au jeu>}. Il compte pour le
// jour où il a été signé : la partie d'un jour se joue ce jour-là.
namespace Daily {

constexpr char ResultKind[] = "result";
constexpr qint64 MaxResultMs = 24LL * 3600 * 1000;
constexpr int StreakDays = 30; // au-delà, l'historique n'est plus synchronisé (cf. History::SyncWindowMs)

QString roundOf(const QDate &dayUtc); // "2026-12-01"
QDate todayUtc(qint64 nowMs);

// Ce qu'un résultat valable rapporte : classé par rank (plus petit d'abord : essais…), puis par chrono
struct Score
{
    bool solved = true; // pas trouvé (Lettro : six essais manqués) : classé après, ne compte pas pour la série
    int rank = 0;
    qint64 ms = 0; // chrono déclaré par le joueur (rien ne permet de le vérifier sans serveur)
};

struct Result
{
    QString player; // cf. GroupNode::playerOf
    QString author; // onion du poste qui l'a publié
    Score score;
    qint64 ts = 0;  // date de publication
    QString id;
};

using PlayerOf = std::function<QString(const QString &onion)>;

class Board
{
public:
    // Les règles du jeu (cf. scriptrules.h) : day, check…
    explicit Board(std::unique_ptr<Apps::ScriptRules> rules);
    ~Board();

    Apps::ScriptRules &rules() { return *m_rules; }

    // Événement de ce jeu (cf. apptable.h : authentique, de cette conversation) ; seuls les résultats comptent
    void add(const Apps::Event &event);
    void clear(); // historique effacé
    // Ce que vaudrait ce contenu publié aujourd'hui (données du jour prêtes) : rien, il ne compterait pour personne
    std::optional<Score> score(const QDate &dayUtc, const QString &payload);

    // Jours dont les données servent : aujourd'hui, et ceux de la série qui ont des résultats
    QList<QDate> neededDays(const QDate &todayUtc) const;
    // Résultats valables du jour, le meilleur de chaque joueur, du meilleur au moins bon. Données du jour prêtes.
    QList<Result> results(const QDate &dayUtc, const PlayerOf &playerOf);
    // Jours consécutifs où au moins la moitié des joueurs a réussi, jusqu'à aujourd'hui (ou hier, si la journée
    // n'est pas encore gagnée : la série n'est pas perdue tant qu'elle n'est pas finie)
    int streak(const QDate &todayUtc, int players, const PlayerOf &playerOf);
    static int needed(int players) { return (players + 1) / 2; }

private:
    std::optional<Score> valid(const Apps::Event &event);

    std::unique_ptr<Apps::ScriptRules> m_rules;
    QMap<QDate, QList<Apps::Event>> m_records;          // jour -> résultats publiés
    QHash<QString, std::optional<Score>> m_checked;      // id -> score (vérifié une seule fois)
};

} // namespace Daily
