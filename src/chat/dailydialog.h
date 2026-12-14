#pragma once
#include "dailyboard.h"

#include <QDate>
#include <QDialog>
#include <QPointer>

class Conversation;
class QHBoxLayout;
class QLabel;
class QTimer;
class QVBoxLayout;

// Fenêtre d'un jeu du jour (cf. dailyboard.h) : les règles, la partie (fournie par le jeu), le chrono, les résultats
// des membres et la série collective.
// Chrono : il part à la première ouverture de la partie du jour (sur ce poste, même après un redémarrage), et
// s'arrête quand elle est finie ; le résultat est alors publié, ou mis en attente du réseau (cf.
// Conversation::submitDaily). Déjà jouée : nos coups, en lecture seule.
class DailyDialog : public QDialog
{
    Q_OBJECT
public:
    DailyDialog(Conversation &conversation, const QString &game, QWidget *parent = nullptr);

protected:
    // À appeler par le jeu, dans son constructeur : sa partie (affichée une fois les données prêtes), puis refresh()
    void setPlayArea(QWidget *area);
    void setRules(const QString &rules); // texte brut, en haut
    QHBoxLayout *actionRow() const { return m_row; } // boutons du jeu, à côté du chrono
    void addBelowActions(QWidget *widget); // sur sa propre ligne, sous le chrono : un texte qui peut s'allonger
    void refresh();

    // Données du jour prêtes, partie pas encore jouée : la préparer (en reprenant
    // Conversation::dailyProgress s'il y en a une en cours)
    virtual void start() = 0;
    // Déjà jouée (ici, ou sur un autre de nos postes) : l'afficher, en lecture seule
    virtual void showPlayed(const QString &payload) = 0;
    // « 1:42 », « 4/6 · 1:42 »…
    virtual QString scoreText(const Daily::Score &score) const;

    // La partie est finie : chrono arrêté, résultat publié (payloadFor reçoit le chrono). False : pas de résultat (le jeu
    // en erreur), ou un résultat qui ne compterait pas ; rien n'est publié, la partie en cours reste gardée
    bool finish(const std::function<std::optional<QString>(qint64 ms)> &payloadFor);

    Conversation *conversation() const;
    Daily::Board *board() const;
    QDate day() const { return m_day; }
    QString game() const { return m_game; }

private:
    void showStatus(const QString &payload);
    void showResults();
    void tick();

    QPointer<Conversation> m_conversation;
    QString m_game;
    QDate m_day;
    bool m_shown = false; // partie affichée (chrono lancé)
    bool m_done = false;  // jouée aujourd'hui
    QVBoxLayout *m_layout;
    QWidget *m_area = nullptr;
    QLabel *m_rules, *m_waiting, *m_chrono, *m_results, *m_streak;
    QHBoxLayout *m_row;
    QTimer *m_timer;
};
