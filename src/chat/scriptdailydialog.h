#pragma once
#include "dailydialog.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <memory>

class AppSession;
class AppView;
class ButtonRow;
class QLabel;
class QTimer;
class SpellChecker;

// La fenêtre d'un jeu du jour en paquet (cf. APP_GUIDE.md, « daily apps » ; dailydialog.h pour le chrono, les résultats et la
// série) : le paquet dessine (AppView) et répond aux entrées ; cette fenêtre garde sa vue et la partie en cours, et
// publie le résultat. Rien de propre à un jeu : tout vient du paquet (celui des règles de la conversation).
// Contrat : start(données, partie gardée, ctx) -> vue ; played(données, contenu publié, ctx) -> vue ;
// render(données, vue, ctx) -> scène ; input(données, vue, événement, ctx) -> {view, hint, save, done} ;
// result(données, vue, ms, ctx) -> contenu à publier. Facultatif : rules(ctx) -> texte en haut ;
// buttons(données, vue, ctx) -> [{id, label, enabled}] à côté du chrono ({action: id} à input) ;
// score({solved, rank, ms, time}, ctx) -> « 4/6 · 1:42 » (sinon le chrono) ; ended(données, vue, ctx) -> texte
// montré une fois la partie finie. Une scène avec "tick": ms (MinTickMs au moins) reçoit {tick} à ce rythme, tant
// que les scènes suivantes le demandent : une animation (Filo : la flèche qui glisse), même la partie finie. Le manifeste peut demander un dictionnaire ("dictionary": "fr") : ctx.isWord.
class ScriptDailyDialog : public DailyDialog
{
    Q_OBJECT
public:
    static constexpr int MaxButtons = 4; // à côté du chrono
    static constexpr int MinTickMs = 50; // une animation : un pas toutes les 50 ms au plus vite

    ScriptDailyDialog(Conversation &conversation, const QString &game, QWidget *parent = nullptr);
    ~ScriptDailyDialog() override;

    AppView *view() const { return m_view; }
    QJsonObject state() const { return m_state; } // vue du jeu : pour les tests
    QString hint() const;
    void input(const QJsonObject &event); // aussi pour les boutons du jeu ({"action": …})

    // Le mot est-il connu du dictionnaire ? Accents, casse, Œ et Æ ignorés ; vrai sans dictionnaire
    static bool known(const SpellChecker *spell, const QString &word);

protected:
    void start() override;
    void showPlayed(const QString &payload) override;
    QString scoreText(const Daily::Score &score) const override;

private:
    QJsonValue dayData() const; // données du jour (le mot, la grille…), celles des règles du tableau
    bool call(const QString &function, const QJsonArray &args, QJsonValue *result) const;
    void render();
    void renderButtons();
    void ended();
    void showHint(const QString &hint, bool lasting = false);

    AppView *m_view;
    QLabel *m_hint;
    QTimer *m_tick; // le {tick} que la scène demande (une animation)
    ButtonRow *m_buttons;
    std::unique_ptr<AppSession> m_session;
    std::unique_ptr<SpellChecker> m_spell;
    QJsonObject m_state;
};
