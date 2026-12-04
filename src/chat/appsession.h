#pragma once
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <functional>
#include <memory>

class AppView;
namespace Apps {
class Script;
struct Package;
}

// Le moteur d'une fenêtre d'app (cf. packagedialog.h, scriptdailydialog.h) : le paquet chargé, son contexte (ses
// ressources comprises), et les appels, dont l'erreur est montrée par showError (« L'app ne peut pas démarrer : … »,
// « L'app ne répond pas : … »). Les messages et les limites des deux fenêtres sont ici.
class AppSession
{
public:
    using ShowError = std::function<void(const QString &message)>;
    explicit AppSession(ShowError showError);
    ~AppSession();
    AppSession(const AppSession &) = delete;
    AppSession &operator=(const AppSession &) = delete;

    bool load(const Apps::Package *package); // nullptr : paquet introuvable ; false : message montré
    bool loaded() const { return m_loaded; }
    QString error() const { return m_error; } // dernière erreur du jeu
    Apps::Script &script() { return *m_script; } // pour setWordCheck
    const QHash<QString, QByteArray> &assets() const { return m_assets; }

    void setContext(const QJsonObject &context);
    // Contexte relu avant chaque appel (l'heure, la partie gardée… changent) ; sinon celui de setContext
    void setContextSource(std::function<QJsonObject()> source) { m_contextSource = std::move(source); }

    bool has(const QString &function) const;
    // false : paquet pas chargé, ou erreur (montrée)
    bool call(const QString &function, const QJsonArray &args, QJsonValue *result);

    // Ce que le joueur fait dans la scène, en événements pour input : {click}, {drag}, {flag}, {key, text}
    static void connectView(AppView *view, QObject *receiver, const std::function<void(const QJsonObject &)> &input);

private:
    ShowError m_showError;
    std::unique_ptr<Apps::Script> m_script;
    QHash<QString, QByteArray> m_assets;
    std::function<QJsonObject()> m_contextSource;
    bool m_loaded = false;
    QString m_error;
};

// Les boutons qu'un paquet demande ([{id, label, enabled}]) : refaits seulement si leurs identifiants changent (celui
// qu'on vient de cliquer est peut-être encore dans son signal), sinon mis à jour sur place. Chacun s'appelle
// « button:<id> » ; il ne prend pas le clavier, qui reste à la scène.
class ButtonRow : public QHBoxLayout
{
    Q_OBJECT
public:
    static constexpr int MaxLabel = 60, MaxId = 64; // caractères
    ButtonRow(QWidget *owner, int maxButtons, std::function<void(const QString &id)> clicked);
    void setButtons(const QJsonArray &buttons); // identifiants vides ou en double ignorés

private:
    QWidget *m_owner;
    int m_max;
    std::function<void(const QString &)> m_clicked;
    QStringList m_ids;
};
