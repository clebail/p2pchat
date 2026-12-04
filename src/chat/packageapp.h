#pragma once
#include "package.h"
#include "packagedialog.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>

#include <functional>
#include <memory>

namespace Apps {
class Script;
class Table;
struct Event;
}

// Un jeu en paquet dans une conversation, tout entier décrit par son paquet (cf. APP_PLATFORM.md, APP_GUIDE.md) : à
// jouer quand on veut ("kind": "free" : le démineur, Cocoban) ou entre membres ("match" : le go), intégré ou installé.
// Ce qui ne dépend pas du jeu :
//   - état : rebuild(événements, ctx), refait une fois par changement de la table (cf. Apps::Table::revision) ;
//   - actions : action(état, demande, ctx) -> {round, kind, payload} ou null, publié par la table ;
//   - annonces : announce(état, événement, ctx) -> [{key, text, ts}], une ligne par clé, une seule fois ;
//   - fenêtre (cf. packagedialog.h) : ctx.me, ctx.now, ctx.names (joueur -> nom affiché, « vous » pour nous),
//     ctx.members (les autres joueurs : [{player, name}]), ctx.round (une manche neuve, liée à ce poste, pour le jeu
//     qui en commence une), et la partie gardée sur ce poste (ctx.progress, save).
// Un jeu installé (paquet reçu, cf. Apps::Library) cite son empreinte dans chaque enregistrement : son contenu
// commence par les 16 premiers chiffres de l'empreinte et « : », retirés avant que le paquet le voie. Les
// enregistrements d'une autre version (ou d'un autre paquet de même identifiant) sont écartés, jamais mêlés : leurs
// manches sont comptées (ctx.otherVersions, notice). Les jeux intégrés ne citent rien.
class PackageApp : public PackageHost
{
    Q_OBJECT
public:
    static constexpr int RebuildBudgetMs = 10000;

    // Les sortes qu'il sait héberger : à jouer quand on veut, parties entre membres
    static bool hosts(const Apps::Package &package);

    // Ce que la conversation fournit : les autres joueurs, le nom d'un poste, une ligne dans le fil
    struct Hooks
    {
        std::function<QList<QPair<QString, QString>>()> members; // (joueur, nom)
        std::function<QString(const QString &onion)> nick;
        std::function<void(const QString &text, const QDateTime &ts)> announce;
        std::function<qint64()> now; // ctx.now (cf. Conversation::now) ; vide : l'heure du système
    };

    PackageApp(Apps::Table &table, Apps::Package package, Hooks hooks, QObject *parent = nullptr);
    ~PackageApp() override;

    const Apps::Package &package() const { return m_package; }
    bool loaded() const { return m_script != nullptr; }

    QJsonObject state() const override;
    QJsonObject context() const override;
    QString act(const QJsonObject &request) override;
    // La remarque sous la page : la dernière erreur du paquet hors de la fenêtre (rebuild, announce, menu, action ;
    // effacée quand la même fonction réussit), et les manches d'une autre version
    QString notice() const override;
    QString progress() const override;
    void setProgress(const QString &progress) override;

    int otherVersions() const; // manches d'une autre version, écartées
    // L'entrée du menu 🧩, si le paquet en écrit une (menu(state, ctx) : « Go : 2 parties vous attendent ») ; vide sinon
    QString menuText() const;

private:
    QJsonObject baseContext() const; // sans manche neuve (rebuild, announce)
    bool own(Apps::Event *event) const; // de cette version (empreinte retirée du contenu) ?
    void announcePending();
    void notifyChanged(); // changed, une fois pour tout ce qui arrive d'ici au prochain tour de la boucle
    // Retient (ou efface) l'erreur d'un appel au paquet ; rend r
    std::optional<QJsonValue> noted(const QString &function, std::optional<QJsonValue> r) const;

    Apps::Table &m_table;
    Apps::Package m_package;
    Hooks m_hooks;
    std::unique_ptr<Apps::Script> m_script; // nul : le paquet ne se charge pas
    mutable QJsonObject m_state;
    mutable quint64 m_revision = 0;
    mutable bool m_valid = false;
    mutable int m_otherVersions = 0;
    mutable QString m_errorIn, m_error; // fonction en erreur, son message
    QString m_prefix; // version citée (cf. Package::recordPrefix) ; vide : jeu intégré
    QList<QJsonObject> m_pending; // événements à annoncer (regroupés : au chargement, un seul rebuild)
    QSet<QString> m_announced;
    bool m_changeQueued = false;
};
