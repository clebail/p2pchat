#pragma once
#include "gotournament.h"

#include <QDialog>
#include <QPointer>

class Conversation;
class GoView;
class QLabel;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QTableWidget;

// Les parties de go d'une conversation (cf. gomatch.h) : la liste à gauche (les nôtres et celles des autres, à
// suivre), la partie choisie à droite. À notre tour, un clic sur le goban joue ; Passer, Abandonner ; un défi reçu
// s'accepte ou se décline, le nôtre se retire. « Nouveau défi… » : un membre, la taille, la couleur.
// Décompte (deux passes) : un clic marque un groupe mort, le score suit ; on propose ce décompte, ou on accepte
// celui de l'adversaire (montré d'office), ou on reprend la partie.
// Délai par coup dépassé : « Réclamer la victoire » (ou, au décompte, « Clore avec mon décompte »).
// Tournois (cf. gotournament.h), en tête de la liste : inscription, lancement par l'organisateur, classement, et
// leurs parties (un clic les ouvre).
// Tout passe par Conversation (un enregistrement publié par action) ; la fenêtre suit goChanged.
class GoDialog : public QDialog
{
    Q_OBJECT
public:
    explicit GoDialog(Conversation &conversation, const QString &matchId = {}, QWidget *parent = nullptr);

    QString currentId() const { return m_current; }
    bool showsTournament() const { return m_tournamentShown; }
    void select(const QString &id, bool tournament = false);
    GoView *view() const { return m_view; }

private:
    void refresh();
    void showCurrent();
    void showMatch();
    void showTournament();
    void challenge();
    void newTournament();
    QString tournamentSummary(const Go::Tournament &t) const;
    QString tournamentName(const Go::Tournament &t, const QString &player) const;
    void act(bool published); // résultat d'une action : rien sans réseau
    void updateCounting();     // boutons et score du décompte, selon le marquage
    QString name(const Go::Match &m, const QString &player) const; // « Vous » en début de phrase, pseudo
    QString summary(const Go::Match &m) const; // ligne de la liste
    QString status(const Go::Match &m) const;  // sous le goban

    QPointer<Conversation> m_conversation;
    QString m_current;
    bool m_tournamentShown = false;
    QListWidget *m_list;
    QStackedWidget *m_stack;
    QWidget *m_matchPanel, *m_tournamentPanel;
    QLabel *m_empty, *m_title, *m_status, *m_hint;
    QLabel *m_tTitle, *m_tStatus;
    QTableWidget *m_standings;
    QListWidget *m_tMatches;
    QPushButton *m_join, *m_leave, *m_start, *m_cancel;
    GoView *m_view;
    QPushButton *m_pass, *m_resign, *m_accept, *m_decline, *m_propose, *m_agree, *m_resume, *m_claim;
    Go::Match m_match;       // celle affichée
    QString m_markedFor;     // partie et propositions pour lesquelles le marquage a été posé
    bool m_refreshing = false;
};
