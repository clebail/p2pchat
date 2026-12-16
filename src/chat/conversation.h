#pragma once
#include "chatview.h"
#include "dailyboard.h"
#include "apptable.h"
#include "groupnode.h"
#include "groupstore.h"
#include "invitation.h"
#include "package.h"

#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QSet>

#include <map>
#include <memory>
#include <optional>

class AppSharing;
class PackageApp;
class QSettings;
class QThread;
namespace Apps {
class Stop;
}

// Une conversation affichable : son état (GroupStore), son groupe (GroupNode) et sa vue (ChatView).
// Elle traite elle-même les signaux de son groupe (messages, lignes système, réactions, fichiers) et
// calcule ce que la fenêtre montre d'elle (nom, aperçu, ligne d'état, notifications). La fenêtre
// principale (MainWindow) en affiche une à la fois et reçoit ses signaux.
class Conversation : public QObject
{
    Q_OBJECT
public:
    Conversation(QSettings &settings, const QString &id, const QString &historyPath,
                 const GroupNode::Timing &timing = {}, QObject *parent = nullptr);
    ~Conversation() override;

    QString id() const { return m_id; }
    GroupStore &store() { return *m_store; }
    const GroupStore &store() const { return *m_store; }
    GroupNode &node() { return *m_node; }
    const GroupNode &node() const { return *m_node; }
    ChatView *view() const { return m_view; } // à placer dans la fenêtre (cf. MainWindow)

    void loadHistory(); // les derniers messages enregistrés, dans la vue
    void leave();       // quitte le groupe ; la conversation garde son nom (historique conservé)

    // ---- Ce que la fenêtre en montre
    bool isBlank() const;         // ni groupe ni historique : page d'accueil
    QString displayName() const;  // nom partagé, sinon pseudos des membres (après un départ : dernier nom connu)
    QString preview() const { return m_preview; } // dernier message, pour la colonne
    QString subtitle() const;     // ligne d'état (HTML) : membres en ligne, « X écrit… »
    QString subtitleToolTip() const; // état détaillé de chaque membre (HTML)
    QString typingText() const;   // vide si personne n'écrit
    QString memberNick(const QString &onion) const; // « Un membre » si inconnu, « votre autre poste » pour les nôtres
    // Le nom d'une personne (clé commune à ses postes liés, cf. person.h) parmi les membres, « vous » pour nous ;
    // vide si elle n'est pas membre (l'auteur d'un jeu, cf. Apps::Package::author)
    QString personName(const QByteArray &personKey) const;
    QList<Member> otherMembers() const; // les membres, sans nos autres postes (postes liés)
    // Avatar d'un membre (cf. avatar.h), image nulle s'il n'en a pas. Les avatars sont communs à toutes les
    // conversations : forgetAvatar est appelé sur chacune quand l'une en reçoit un nouveau.
    QImage avatarOf(const QString &onion) const;
    void forgetAvatar(const QString &onion);
    QImage conversationAvatar() const; // choisi par un administrateur ; image nulle : aucun
    // Son rond : l'image, sinon l'initiale du nom partagé et une couleur tirée du groupe, les mêmes chez tous
    // les membres (sans nom partagé, chacun voit les pseudos des autres : l'initiale diffère alors)
    QPixmap avatarPixmap(int side, qreal ratio) const;
    QStringList mentionNames() const; // pseudos reconnus dans les « @… » (membres, nous, « tous »)

    // ---- Non-lus (la fenêtre décide quand en ajouter : conversation cachée ou fenêtre en arrière-plan).
    // Les messages lus ici le sont sur nos autres postes, et inversement (cf. devicesync.h) : lus est émis.
    int unread() const { return int(m_unread.size()); }
    // Gardés d'un lancement à l'autre (cf. GroupStore::unreadMessages) : retrouvés par loadHistory
    void addUnread(const QStringList &ids, qint64 firstTs); // séparateur « Nouveaux messages » à partir de firstTs
    void markRead();                                        // retour sur la conversation
    void markSeen(const QStringList &ids);                  // arrivés sous nos yeux : lus aussitôt
    bool markReadElsewhere(const QStringList &ids);         // lus sur un autre de nos postes ; true : du nouveau

    void appendSystem(const QString &text);

    // ---- Jeux du jour (cf. dailyboard.h) : Haze… Indisponibles (nullptr) tant que la conversation n'a pas
    // d'identifiant (gouvernance pas encore reçue) : la partie du jour en dépend.
    QStringList dailyGames() const;           // intégrés, puis installés
    static QStringList builtInDailyGames();
    Daily::Board *daily(const QString &game);
    const Apps::Package *dailyPackage(const QString &game); // celui de ses règles ; nullptr comme daily
    Daily::PlayerOf dailyPlayerOf() const;
    QString dailyPlayer() const; // nous
    // Données utiles (aujourd'hui, jours de la série) calculées hors du fil de l'interface ; dailyChanged une fois
    // prêtes. dailyReady : toutes prêtes.
    void prepareDaily(const QString &game);
    bool dailyReady(const QString &game);
    // Chrono : début de notre partie du jour sur ce poste, gardé d'un lancement à l'autre (0 : pas commencée)
    qint64 dailyStartedAt(const QString &game, const QDate &dayUtc) const;
    void startDaily(const QString &game, const QDate &dayUtc, qint64 nowMs);
    // Partie du jour en cours sur ce poste : ses coups (format choisi par le jeu), gardés d'un lancement à l'autre
    // jusqu'à la fin de la partie ; ceux d'un autre jour sont ignorés. Jamais publiés.
    QString dailyProgress(const QString &game, const QDate &dayUtc) const;
    void setDailyProgress(const QString &game, const QDate &dayUtc, const QString &moves); // vide : effacée
    // Notre résultat du jour (le meilleur), publié ou en attente du réseau : son contenu
    bool dailyResult(const QString &game, const QDate &dayUtc, QString *payload);
    // Publie notre résultat du jour ; false : pas de réseau, il partira dès que possible (gardé d'un lancement à
    // l'autre, avec l'heure où la partie a été finie : il reste valable même publié le lendemain)
    bool submitDaily(const QString &game, const QString &payload);
    bool dailyPending(const QString &game) const; // un résultat attend le réseau
    static QString formatDuration(qint64 ms);              // « 1:42 », « 1:02:05 »
    // L'heure des jeux : le jour UTC des jeux du jour, leurs chronos, ctx.now des apps. Celle du système, ou une
    // horloge de test (un test ne passe pas minuit sans le vouloir, et peut passer au lendemain)
    using Clock = std::function<qint64()>;
    void setClock(Clock clock) { m_clock = std::move(clock); }
    qint64 now() const;

    // Les autres personnes de la conversation (joueur, pseudo), une fois chacune : ctx.members des jeux
    QList<QPair<QString, QString>> otherPlayers() const;
    // Jeux tout entiers en paquet, servis par l'hôte générique (cf. packageapp.h) : à jouer quand on veut ("kind":
    // "free" : démineur, Cocoban), parties entre membres ("match" : le go)
    static QStringList hostedApps(); // paquets intégrés de ces sortes : ceux à jouer quand on veut, puis les autres
    PackageApp *packageApp(const QString &game) const; // nullptr si ce n'en est pas un
    // Les jeux installés sur ce poste (cf. Apps::Library) qu'un PackageApp sait héberger : un hôte et une table
    // chacun ; une autre version remplace l'hôte (la table reste), un jeu désinstallé perd les deux. À donner avant
    // loadHistory : ses enregistrements chargés sont alors annoncés comme ceux des jeux intégrés
    // Un jeu du jour installé est servi comme un intégré (daily, fenêtre, annonces) ; ses résultats citent son
    // empreinte comme ceux des autres jeux installés (cf. packageapp.h), ceux d'une autre version sont écartés
    void setInstalledApps(const QList<Apps::Package> &packages);
    // Le menu 🧩 : les jeux du jour intégrés, les apps intégrées (à jouer quand on veut, puis parties entre membres),
    // puis les installées, dans l'ordre de setInstalledApps. Texte : celui que le paquet écrit (menu : « Go : 2
    // parties vous attendent »), sinon nom et description ; ✔ devant un jeu du jour déjà joué aujourd'hui (demandé
    // seulement si ses données sont prêtes : jamais de calcul de grille dans le fil de l'interface)
    struct AppEntry
    {
        enum Section { BuiltInDaily, BuiltIn, Installed };
        QString id, icon, text;
        Section section = BuiltIn;
        bool daily = false;
        bool played = false;
    };
    QList<AppEntry> apps();
    // Les apps que d'autres membres utilisent et que nous n'avons pas : les demander, répondre aux demandes
    AppSharing &appSharing() const { return *m_appSharing; }
    void setAuthorVerified(const QString &onion, bool verified) { m_view->setAuthorVerified(onion, verified); }
    // Notifications de cette conversation (cf. notifications.h, réglage « ne pas déranger » à part)
    bool notificationsAllowed(bool forMe, qint64 pausedUntil, qint64 nowMs) const;
    static QString notificationBody(const QJsonObject &msg); // texte, ou « 📎 nom », « 📷 légende »

signals:
    void changed(); // nom, aperçu, non-lus, membres, connexions : colonne et en-tête à redessiner
    // Messages reçus (ids : leurs identifiants ; plusieurs : rattrapage groupé), sauf ceux déjà lus sur un autre
    // de nos postes : de quoi notifier
    void messagesArrived(const QStringList &ids, const QString &title, const QString &text, qint64 firstTs,
                         bool forMe);
    void read(); // des messages ont été lus ici : nos autres postes sont à prévenir
    void excludedFromGroup(const QString &byNick);
    void avatarChanged(const QString &onion); // reçu par cette conversation : les autres oublient l'ancien
    void directInvitation(const QString &fromNick, const Invitation &invitation, const QString &name);
    // Actions de la vue qui demandent la fenêtre (citation, dialogues)
    void replyRequested(const QString &id, const QString &author, const QString &text);
    void editRequested(const QString &id, const QString &text);
    void deleteRequested(const QString &id);
    void linkClicked(const QString &url);
    void openFileRequested(const QString &fileId, const QString &name); // name : celui du message cliqué
    void saveFileRequested(const QString &fileId, const QString &name);
    void dailyChanged(const QString &game); // données prêtes, nouveau résultat

private:
    void connectNode();
    void connectView();
    void appendMessage(const QJsonObject &msg, bool mine, GroupNode::Trust trust);
    void onMessagesReceived(const QList<QJsonObject> &messages, bool catchUp);
    bool mentionsMe(const QJsonObject &msg) const;
    bool repliesToMe(const QJsonObject &msg) const;
    QString notificationTitle(const QJsonObject &msg) const;
    QList<ChatEntry::Reaction> reactionSummary(const QString &id) const;
    void updateFileEntry(const QString &fileId);
    void onMessageEdited(const QString &id); // modifié ou supprimé : la vue (et l'aperçu) suivent
    void rememberName(); // nom affiché tant qu'on est membre, gardé quand on ne l'est plus
    void keepName();
    // Jeux : une table par jeu (cf. apptable.h), créées avec nous, avant le chargement de l'historique ; nullptr : pas
    // (ou plus : désinstallé, sa fenêtre peut être encore ouverte) un de nos jeux
    Apps::Table *table(const QString &game) const;
    void onDailyEvent(const QString &game, Apps::Event event);
    std::unique_ptr<PackageApp> makePackageApp(Apps::Table &table, const Apps::Package &package);
    void dropDaily(const QString &game); // son tableau (calcul en cours attendu), ses annonces
    void onHistoryCleared();
    QString dailyTag(const QString &game) const; // vide : jeu intégré
    bool ownDaily(const QString &game, Apps::Event *event) const; // de cette version (empreinte retirée) ?
    void announceDaily(const QString &game); // résultats valables, données prêtes : une ligne chacun, à leur date
    void publishPendingDaily();
    QString dailyAnnouncement(const QString &game, const Daily::Result &r) const;

    QString m_id;
    std::unique_ptr<GroupStore> m_store;
    std::unique_ptr<GroupNode> m_node;
    QPointer<ChatView> m_view; // sans parent : rangée ensuite dans la fenêtre, supprimée avec nous
    QStringList m_unread; // identifiants des messages non lus
    std::optional<QHash<QString, qint64>> m_loaded; // pendant loadHistory : messages affichés (identifiant, date)
    QString m_preview, m_previewId; // dernier message affiché, et son identifiant
    QString m_knownName;
    mutable QHash<QString, QImage> m_avatars; // décodés (image nulle : pas d'avatar)
    mutable std::optional<QImage> m_conversationAvatar; // décodé à la première demande
    struct DailyGame
    {
        std::unique_ptr<Daily::Board> board;
        QString groupId;               // celui du tableau (la conversation peut en changer : groupe rejoint)
        QThread *worker = nullptr;     // calcul des données en cours
        std::shared_ptr<Apps::Stop> stop; // le sien
        QList<Apps::Event> announce;  // résultats à annoncer dans la conversation (données pas encore prêtes)
        QSet<QString> announced;       // déjà annoncés
        bool queued = false;           // événements arrivés, traités au prochain tour de la boucle
    };
    std::map<QString, DailyGame> m_daily; // jeu -> état
    void stopDaily(DailyGame &d); // calcul en cours interrompu, attendu (il lit les règles) ; son résultat est perdu
    QHash<QString, Apps::Package> m_installedDaily; // jeux du jour installés
    Clock m_clock; // vide : l'heure du système
    QList<Apps::Package> m_installed;               // ceux qu'on sait héberger, dans l'ordre donné (menu)
    std::unique_ptr<AppSharing> m_appSharing;
    std::map<QString, std::unique_ptr<Apps::Table>> m_tables; // jeu -> sa table
    std::map<QString, std::unique_ptr<PackageApp>> m_packageApps; // jeu -> son hôte (après m_tables : détruits avant)
};
