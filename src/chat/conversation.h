#pragma once
#include "chatview.h"
#include "dailyboard.h"
#include "gotournament.h"
#include "groupnode.h"
#include "groupstore.h"
#include "invitation.h"

#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QSet>

#include <map>
#include <memory>
#include <optional>

class QSettings;
class QThread;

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
    static QStringList dailyGames(); // jeux connus
    Daily::Board *daily(const QString &game);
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

    // ---- Go (cf. gomatch.h) : parties entre deux membres, coup par coup ; les autres les suivent. Chaque action
    // publie un enregistrement : impossible sans réseau (false, ou identifiant vide).
    QList<Go::Match> goMatches() const; // les plus récemment actives d'abord
    Go::Match goMatch(const QString &id) const;
    QString goPlayerName(const Go::Match &match, const QString &player) const; // « vous », pseudo
    QString goPlayerName(const Go::Tournament &tournament, const QString &player) const;
    // Qui défier : les autres personnes de la conversation (joueur, pseudo), une fois chacune
    QList<QPair<QString, QString>> goOpponents() const;
    QString challengeGo(const QString &opponentPlayer, int size, Go::Stone ourColor,
                        int moveDays = Go::DefaultMoveDays); // id de la partie
    bool answerGo(const QString &id, bool accept); // défi reçu : accepté ou décliné ; le nôtre : retiré (false)
    bool playGo(const QString &id, int point);     // Go::Pass pour passer
    bool resignGo(const QString &id);
    // Décompte (deux passes de suite) : proposer les pierres mortes, accepter la dernière proposition de
    // l'adversaire, ou reprendre la partie
    bool proposeGoCount(const QString &id, const QSet<int> &dead);
    bool agreeGoCount(const QString &id, const QString &proposalId);
    bool resumeGo(const QString &id);
    // Délai dépassé (cf. Go::Match::timeoutClaim) : victoire, ou notre décompte resté sans réponse
    bool claimGoTimeout(const QString &id);
    // Tournois (cf. gotournament.h) : on en organise un, les membres s'inscrivent, l'organisateur le lance (toutes
    // les parties commencent) ou l'annule
    QList<Go::Tournament> goTournaments() const; // les plus récents d'abord
    Go::Tournament goTournament(const QString &id) const;
    QString createGoTournament(const QString &name, int size, int moveDays); // id du tournoi
    bool joinGoTournament(const QString &id, bool join);
    bool startGoTournament(const QString &id); // les MaxPlayers premiers inscrits
    bool cancelGoTournament(const QString &id);
    static QString formatPoints(int halves); // « 3,5 », « 12 »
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
    void openFileRequested(const QString &fileId);
    void saveFileRequested(const QString &fileId);
    void dailyChanged(const QString &game); // données prêtes, nouveau résultat
    void goChanged(const QString &id);       // partie de go : défi, réponse, coup, abandon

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
    void onGameRecord(const QJsonObject &record, bool mine);
    void announceDaily(const QString &game); // résultats valables, données prêtes : une ligne chacun, à leur date
    void publishPendingDaily();
    QString dailyAnnouncement(const QString &game, const Daily::Result &r) const;
    // Parties et tournois de go : conversation_go.cpp
    bool sendGo(const QString &id, const char *kind, const QString &payload = {}); // faux : pas publié
    QList<Go::Record> goRecords() const;
    // Parties et tournois reconstitués une fois, tant que rien ne change (enregistrements, postes liés)
    struct GoState
    {
        quint64 revision = 0, players = 0;
        bool valid = false;
        QList<Go::Record> records;
        QList<Go::Match> matches;
        QList<Go::Tournament> tournaments;
        QHash<QString, int> matchAt, tournamentAt; // id -> rang dans la liste
    };
    const GoState &goState() const;
    void announceGo(); // enregistrements arrivés (cf. m_goPending) : une ligne pour ceux qui comptent
    QString goAnnouncement(const Go::Match &match, const Go::Record &record) const;
    QString goTournamentAnnouncement(const Go::Tournament &tournament, const Go::Record &record) const;
    QString goTournamentEnd(const Go::Tournament &tournament) const;
    QString goName(const QHash<QString, QString> &authorOf, const QString &player) const;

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
        QList<QJsonObject> announce;   // résultats à annoncer dans la conversation (données pas encore prêtes)
        QSet<QString> announced;       // déjà annoncés
    };
    std::map<QString, DailyGame> m_daily; // jeu -> état
    QList<Go::Record> m_goPending;         // à annoncer (regroupés : au chargement, une partie est rejouée une fois)
    QSet<QString> m_goAnnounced;
    mutable GoState m_go;
    quint64 m_playersRevision = 0; // postes liés ou déliés : les joueurs des enregistrements changent
};
