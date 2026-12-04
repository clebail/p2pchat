#pragma once
#include <QDialog>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>

#include <functional>
#include <memory>
#include <optional>

class AppSession;
class AppView;
class ButtonRow;
class QLabel;
class QListWidget;
class QTimer;
class QHBoxLayout;
class QVBoxLayout;
namespace Apps {
class Script;
struct Package;
}

// Ce que la fenêtre d'un jeu à plusieurs demande à l'application (PackageApp, cf. packageapp.h ; un faux, pour les
// tests) : l'état reconstitué, le contexte du paquet, et l'exécution des actions
class PackageHost : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    virtual QJsonObject state() const = 0;   // cf. rebuild
    virtual QJsonObject context() const = 0; // me, now, names, members (les autres joueurs : [{player, name}])
    virtual QString act(const QJsonObject &request) = 0; // vérifiée (action), publiée : sa manche ; vide sinon
    // Ce que le jeu garde sur ce poste d'une ouverture à l'autre (une partie pas finie) : ctx.progress, et save
    virtual QString progress() const { return {}; }
    virtual void setProgress(const QString &) {}
    // Une remarque de l'application sous la page (des parties d'une autre version écartées…) ; vide : aucune
    virtual QString notice() const { return {}; }

signals:
    void changed(); // état reconstitué à nouveau (un enregistrement est arrivé)
};

// La fenêtre d'un jeu à plusieurs en paquet (cf. APP_GUIDE.md, « free and match apps ») : le paquet décrit une page, l'application la
// rend avec ses propres widgets et lui renvoie les événements.
//   start(state, ctx)               -> vue (locale à cette fenêtre : la partie choisie, un marquage…)
//   page(state, vue, ctx)           -> {sidebar: {items: [{id, title, subtitle, group}], selected, buttons},
//                                       main: [bloc, …], tick: ms (facultatif, MinTickMs au moins : {tick} plus
//                                       souvent qu'à chaque minute, pour un chrono ou une animation)}
//     blocs : {text, style: title|normal|hint|error, align: center}, {scene} (cf. appview.h),
//             {buttons: [{id, label, enabled, primary, confirm}]}, {table: {columns, rows, stretch}},
//             {list: {items: [{id, title, subtitle}]}}
//   input(state, vue, événement, ctx) -> {view, hint, form, act, save}
//     événements : {select: id} (colonne de gauche), {click: id} (bouton, élément de liste ou de scène),
//                  {drag: id}, {flag: id} (clic droit sur un élément de scène), {key, text}, {form: id, values},
//                  {tick} (chaque minute, ou selon la page), {result: {ok, round, request}},
//                  {changed} (à l'ouverture, et à chaque nouvel état reconstitué)
//     form : {id, title, submit, fields: [{id, type: choice|text, label, options: [{value, label}], value,
//            maxLength}]}, montré en fenêtre modale ; act : une action, faite par l'application (PackageHost::act),
//            dont le résultat revient en événement {result} ; save : texte gardé sur ce poste (PackageHost::progress,
//            rendu au jeu dans ctx.progress), null pour l'effacer
// Publier ne se fait que pour le joueur : act ou form n'est suivi qu'après un geste (choix, clic, glissé, clic
// droit, touche, formulaire validé), une seule fois par geste (le go : un clic ouvre le formulaire, le formulaire
// validé publie) ; les {tick} des GestureMs qui suivent peuvent s'en servir s'il n'a pas servi (la marche de Cocoban
// publie à l'arrivée), jamais {changed} ni {result}. Un {tick} ou un
// {changed} qui arrive pendant un autre événement (formulaire ouvert…) est ignoré.
// Tout le texte est brut ; les pages démesurées sont tronquées (MaxBlocks, MaxItems).
// La fenêtre ajoute au contexte de l'hôte ctx.progress (la partie gardée) et ctx.monthName (le mois en cours, dans la
// langue de l'application, pour un texte proposé : le « Tournoi de décembre » du go ; le bac à sable n'a pas Date).
class PackageDialog : public QDialog
{
    Q_OBJECT
public:
    static constexpr int MaxBlocks = 40, MaxItems = 500, MaxSidebarButtons = 6;
    static constexpr int MinTickMs = 50; // une animation : un pas toutes les 50 ms au plus vite
    static constexpr int GestureMs = 60 * 1000; // ce qu'un geste permet encore aux {tick} qui le suivent
    // Réponse à un formulaire (les tests y répondent sans fenêtre modale) : nullopt pour l'annuler
    using FormAnswer = std::function<std::optional<QJsonObject>(const QJsonObject &form)>;
    using Confirm = std::function<bool(const QString &question)>;

    PackageDialog(PackageHost &host, const Apps::Package &package, QWidget *parent = nullptr);
    ~PackageDialog() override;

    void input(const QJsonObject &event);
    QJsonObject view() const { return m_view; }
    QJsonObject page() const { return m_page; }
    AppView *scene() const { return m_scene; }
    QString error() const; // dernière erreur du paquet
    void setFormAnswer(const FormAnswer &answer) { m_formAnswer = answer; }
    void setConfirm(const Confirm &confirm) { m_confirm = confirm; }

protected:
    void showEvent(QShowEvent *e) override;

private:
    void focusScene();
    bool call(const QString &function, const QJsonArray &args, QJsonValue *result);
    QJsonObject context() const;
    void render();
    void renderSidebar(const QJsonObject &sidebar);
    void renderMain(const QJsonArray &blocks);
    void showForm(const QJsonObject &form);
    void showHint(const QString &hint);

    QPointer<PackageHost> m_host;
    std::unique_ptr<AppSession> m_session;
    QJsonObject m_view, m_page;
    FormAnswer m_formAnswer;
    Confirm m_confirm;
    QListWidget *m_sidebar;
    ButtonRow *m_sidebarButtons;
    QWidget *m_mainArea = nullptr; // refait à chaque page, sauf la scène
    QVBoxLayout *m_mainLayout;
    AppView *m_scene;
    QLabel *m_hint;
    QLabel *m_notice;
    bool m_rendering = false;
    int m_depth = 0;                       // événements en cours de traitement (un {result} suit son act)
    qint64 m_gestureAt = 0;                // dernier geste du joueur
    bool m_mayUse = false;                 // pas encore servi : une action ou un formulaire
    QJsonObject m_sidebarShown; // refaite seulement si elle change (le chrono refait la page chaque seconde)
    QJsonArray m_mainShown;     // blocs affichés, scène retirée : s'ils restent les mêmes, seule la scène change
    QTimer *m_tick;
};
