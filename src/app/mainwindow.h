#pragma once
#include "appsharing.h"
#include "attachment.h"
#include "chatview.h"
#include "conversation.h"
#include "conversations.h"
#include "devicesync.h"
#include "groupnode.h"
#include "groupstore.h"
#include "invitation.h"
#include "nodetransport.h"
#include "browserbridge.h"
#include "browserhost.h"
#include "passwordsync.h"
#include "passwordtools.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMainWindow>
#include <QPointer>
#include <QSet>
#include <QSettings>
#include <QTimer>

namespace Apps {
class Library;
}
namespace Passwords {
class PasswordDialog;
}
namespace FolderSync {
class FolderDialog;
}

#include <functional>
#include <memory>
#include <vector>

class SpellChecker;
class QAction;
class QListWidget;
class QListWidgetItem;
class QLabel;
class QMenu;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QSystemTrayIcon;
class Composer;
class MentionCompleter;
class QDragEnterEvent;
class QDropEvent;
class QResizeEvent;
class QMimeData;
class Notifier;
class QToolButton;
class TerminalSession;
class TerminalSharing;
class TorService;

class Switchboard;
class QTcpSocket;
namespace DeviceLink {
struct Profile;
struct Offer;
} // namespace DeviceLink

// Fenêtre principale : la liste des conversations, celle affichée, Tor, les notifications et la console
// partagée. Chaque conversation (connexions, synchronisation, historique) est un GroupNode.

class MainWindow : public QMainWindow, private DeviceSync::Hooks
{
    Q_OBJECT
public:
    // Copies en clair des fichiers ouverts (cf. openFile) : effacées au démarrage et à la fermeture
    static QString openedFilesDir();
    static void clearOpenedFiles();

    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;
    // Affiche la fenêtre (depuis la zone de notification, une notification ou une autre instance lancée)
    void showAndRaise();

protected:
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    // Glisser-déposer d'une image n'importe où sur la fenêtre (la zone de saisie gère le sien et le collage)
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    // Téléphone (cf. phone.h) : touche retour
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    // Conversations (cf. conversation.h) : une affichée à la fois
    Conversation *openConversation(const QString &id); // existante (réglages, historique) ou nouvelle
    Conversation *newConversation();
    void closeConversation(Conversation *c); // la supprime : réglages, historique, fichiers
    Conversation *conversationById(const QString &id) const;
    void showConversation(Conversation *c);
    void updateConversationItem(Conversation *c);
    void onConversationChanged(Conversation *c);
    void startConversation(); // ⋮ → Nouvelle conversation
    void renameConversation();
    void deleteConversation();
    void appendSystem(const QString &text) { m_shown->appendSystem(text); }

    // Interface
    // Construction de la fenêtre (mainwindow_ui.cpp)
    void buildUi();
    void applyTheme(); // feuille de style et icônes dessinées aux couleurs du thème (clair ou sombre)
    QWidget *buildSidebar(QWidget *parent);
    QWidget *buildTopBar(QWidget *parent);
    QMenu *buildMainMenu(QWidget *parent);
    QWidget *buildSearchBar(QWidget *parent);
    QWidget *buildHome(QWidget *parent);
    QWidget *buildClosableBar(QWidget *parent, const QList<QWidget *> &content, const QString &closeTip,
                              void (MainWindow::*onClose)());
    QWidget *buildComposerBar(QWidget *parent);
    // Téléphone : affiche la liste (true) ou la conversation (false), une seule page à la fois
    void setSidebarVisible(bool visible);
    bool isNarrow() const;
    void goBack(); // téléphone, touche retour : de la conversation à la liste, de la liste à l'arrière-plan
    void updateStatus(); // en-tête et zone de saisie, pour la conversation affichée
    // Réponse avec citation : bandeau au-dessus de la zone de saisie
    void startReply(const QString &id, const QString &author, const QString &text);
    void cancelReply(); // annule aussi une modification en cours
    // Modification d'un de nos messages : bandeau au-dessus de la zone de saisie, Entrée enregistre
    void startEdit(const QString &id, const QString &text);
    void confirmDelete(const QString &id);
    // Image jointe au message en cours d'écriture (aperçu au-dessus de la zone de saisie)
    void chooseAttachment();
    void attachPath(const QString &path); // image, ou fichier joint
    bool attachFromMime(const QMimeData *mime); // false : rien d'utilisable
    void attachPrepared(const Attachment::Prepared &prepared);
    void cancelImage();

    // Fichiers joints (cf. filestore.h)
    void openFile(const QString &fileId, const QString &name);   // avertissement avant un programme ou un script
    void saveFileAs(const QString &fileId, const QString &name);
    // Jeux installés (cf. library.h) : un .p2papp ouvert depuis la conversation s'installe au lieu de s'ouvrir
    void installApp(const QByteArray &archive);
    void installAppFromFile();
    void shareApp(const QString &id); // joint son fichier au prochain message de la conversation affichée
    QString appFile(const QString &id); // copie de son fichier .p2papp, prête à joindre ; vide si impossible
    // Apps que d'autres membres utilisent et que nous n'avons pas (cf. appsharing.h) : bandeau au-dessus de la
    // saisie (demander, installer, ignorer), réponse automatique aux demandes des autres
    AppSharing::File appToShare(const QString &app);
    void updateAppBar();
    void appBarClicked();
    void dismissApp();
    void fetchOfferedApps(Conversation *c);
    void showInstalledApps();

    // « Alice écrit… » : signal envoyé aux membres connectés, au plus toutes les 3 s pendant la frappe
    void onTyping();

    // Recherche dans la conversation (Ctrl+F)
    void openSearch();
    void closeSearch();

    // Lien cliqué : ouvert dans le navigateur, hors Tor (confirmation la première fois)
    void openLink(const QString &url);
    void clearConversation();
    void setupTray();
    void updateUnread();

    // Tor
    void startTor();
    void onTorFailed(const QString &error);

    // Mise en relation
    void invite();
    void showInvitation();
    void join();
    void joinWith(const Invitation &invitation); // conversation déjà connue, vierge affichée, ou nouvelle
    // Invitation directe (version 12) : nouvelle conversation avec des membres de celle affichée
    void chooseConversationMembers();
    void startConversationWith(const QStringList &onions, const QString &name);
    void askDirectInvitation(Conversation *from, const QString &nick, const Invitation &invitation,
                             const QString &name);
    // Postes liés (mainwindow_link.cpp, cf. devicelink.h)
    void linkAnotherDevice(); // ce poste donne son identité à un nouveau
    void linkThisDevice();    // ce poste prend celle d'un autre
    void applyLink(const DeviceLink::Profile &profile, const DeviceLink::Offer &offer);
    // Nos postes liés (⋮ → Mes postes → Postes liés…), et les délier (révocation signée, cf. person.h)
    void showMyDevices();
    bool unlinkDevice(const QString &onion);
    void onUnlinked(); // ce poste a été délié depuis un autre
    // Synchronisation entre nos postes (mainwindow_sync.cpp, cf. devicesync.h) : groupe caché de nos postes, et ce qu'il demande
    void setupDeviceSync();
    // Mots de passe (⋮ → Mots de passe…, cf. passwordstore.h) : le coffre personnel, synchronisé entre nos postes
    void showPasswords();
    void setupPasswordSync(Conversation *c); // son coffre partagé, entre ses membres
    void setupBrowserBridge();               // l'extension de navigateur (cf. browserbridge.h)
    void setupBrowserExtension();            // déclarée au navigateur, déposée dans un dossier, expliquée
    // Dossiers synchronisés entre nos postes (⋮ → Mes postes → Dossiers synchronisés…, cf. syncengine.h) : le moteur,
    // dès que l'adresse de ce poste est connue (l'index d'un dossier y est lié)
    void setupFolderSync();
    void showFolders();
    QString deviceOnion() const; // notre adresse : celle de Tor, ou la dernière connue (avant qu'il soit prêt)
    bool hasOtherDevices() const;
    // Groupe d'une conversation : celui de sa gouvernance, ou, pas encore arrivée, celui du code d'invitation
    // (sans lui, une conversation rejointe en attente serait rejointe une seconde fois)
    static QString groupOf(const Conversation &c);
    Conversation *conversationByGroup(const QString &groupId) const;
    QStringList joinedGroups() const override;
    QString localName(const QString &groupId) const override;
    std::optional<Invitation> invitationFor(const QString &groupId, const QString &onion,
                                            const QByteArray &key) override;
    bool joinConversation(const Invitation &invitation, const QString &name) override;
    void leaveConversation(const QString &groupId) override;
    QStringList words() const override;
    QStringList readMessages(const QString &groupId) const override;
    bool markReadElsewhere(const QString &groupId, const QStringList &ids) override;
    QString notifyMode(const QString &groupId, qint64 *timestampMs) const override;
    void setNotifyMode(const QString &groupId, const QString &mode, qint64 timestampMs) override;
    QString draft(const QString &groupId, qint64 *timestampMs) const override;
    void setDraft(const QString &groupId, const QString &text, qint64 timestampMs) override;
    // Brouillon de la conversation affichée : enregistré (et nos autres postes prévenus) s'il a changé
    void saveDraft(bool publish = true);
    void profileChanged(bool nickname, bool avatar, const QStringList &newWords) override;
    void addWords(const QStringList &words); // dictionnaire personnel
    bool joinLinked(const Invitation &invitation, const QString &name); // false : déjà membre, ou refusé
    void showNotice(const QString &title, const QString &text); // avis, sans bloquer la boucle d'événements
    QTcpSocket *dialTor(const QString &onion); // connexion lancée par le proxy de Tor ; nullptr : Tor arrêté

    QString memberNick(const QString &onion) const { return m_shown->memberNick(onion); }
    // Messages reçus dans c : non-lus si elle est cachée ou la fenêtre en arrière-plan, puis notification
    // (cf. Conversation::messagesArrived)
    void onMessagesArrived(Conversation *c, const QStringList &ids, const QString &title, const QString &text,
                           qint64 firstTs, bool forMe);
    void buildNotificationMenu(QMenu *menu);

    void reconnectNow(); // Tor en panne : relancé ; sinon, le groupe rappelle tout le monde
    void sendCurrent();

    // Console partagée : négociation dans TerminalSharing, ici les questions posées
    void setupTerminalSharing(Conversation *c);
    void shareTerminal();
    void askTerminalOffer(Conversation *c, const QString &nick, bool control);

    void changeNickname();
    // Langue de l'interface : automatique, français, anglais (appliquée au prochain démarrage)
    void buildLanguageMenu(QMenu *menu);
    // Correcteur orthographique : réglage « spelling/language » (vide : langue de l'interface, "fr", "en",
    // "off") et dictionnaire personnel (« spelling/words »)
    void buildSpellingMenu(QMenu *menu);
    void applySpelling();
    void changeAvatar(); // le nôtre, commun à toutes les conversations (cf. avatar.h)
    void changeConversationAvatar(); // administrateurs : le même pour tous les membres
    // Choix d'un avatar : aperçu (dessiné par preview, à la taille demandée), Choisir une image…, Retirer
    void avatarDialog(const QString &title, const QString &note, const std::function<QByteArray()> &current,
                      const std::function<QPixmap(int side)> &preview,
                      const std::function<bool(const QByteArray &, QString *)> &apply);
    // Code de sécurité (cf. safetynumber.h) : choix du membre, puis comparaison de vive voix
    void verifyMember();
    // Membres (⋮ → Membres…) : rôles, présence, exclusion et renouvellement du secret (administrateurs)
    void showMembers();
    void openDaily(const QString &game); // un jeu du jour de la conversation affichée (cf. dailydialog.h)
    void openPackage(const QString &game); // un jeu tout entier en paquet (cf. packageapp.h) : démineur, Cocoban
    void confirmExclude(const QString &onion);
    void confirmAdmin(const QString &onion); // nommer, ou retirer le rôle (à un autre ou à nous)
    void confirmRenewSecret();
    void showSafetyNumber(const QString &onion);
    void resetAll();

    static QString dataDir();

    QSettings m_settings;
    Conversations m_conversations{m_settings, dataDir()};
    std::vector<std::unique_ptr<Conversation>> m_convs; // dans l'ordre de la colonne
    QHash<Conversation *, QListWidgetItem *> m_items;   // ligne de chacune dans la colonne
    QHash<Conversation *, TerminalSharing *> m_sharings; // console partagée de chacune
    // Conversation affichée, et raccourcis vers son état, son groupe, sa vue et sa console
    // Groupe caché de nos postes liés (cf. devicesync.h) ; son état sert aussi pour l'identité commune
    std::unique_ptr<GroupStore> m_selfStore;
    std::unique_ptr<GroupNode> m_selfNode;
    std::unique_ptr<DeviceSync::Engine> m_sync;
    std::unique_ptr<Passwords::DeviceDirectory> m_pwDirectory;
    std::unique_ptr<Passwords::Store> m_passwords;
    std::unique_ptr<Passwords::Sync> m_pwSync;
    QHash<Conversation *, Passwords::Sync *> m_pwSyncs; // coffre partagé de chaque conversation
    QPointer<Passwords::PasswordDialog> m_pwDialog;
    Passwords::BrowserBridge *m_browserBridge = nullptr;
    QTimer *m_pwLock = nullptr; // le coffre se verrouille un peu après la fermeture de sa fenêtre
    std::unique_ptr<FolderSync::Engine> m_folderSync;
    std::unique_ptr<FolderSync::NodeTransport> m_folderTransport; // détruit avant le moteur
    QPointer<FolderSync::FolderDialog> m_folderDialog;
    QSet<QString> m_folderOffersShown; // offres déjà signalées (poste + dossier)
    QTimer *m_syncCheck = nullptr; // conversations rejointes ici : nos postes prévenus (regroupé)
    QTimer *m_draftSave = nullptr;   // brouillon enregistré un peu après la dernière frappe
    QTimer *m_syncPublish = nullptr; // lus ici, mode de notification changé : nos postes prévenus (regroupé)
    Conversation *m_shown = nullptr;
    GroupStore *m_group = nullptr;
    GroupNode *m_node = nullptr;
    Switchboard *m_board = nullptr;
    TorService *m_tor = nullptr;
    QString m_onion; // notre adresse, une fois Tor prêt
    QString m_torStatus, m_torError;
    QString m_inviteFor;      // conversation dont le code s'affichera quand Tor sera prêt
    QString m_lastNotified;   // conversation de la dernière notification (ouverte par un clic dessus)

    int m_unread = 0; // toutes conversations confondues

    TerminalSharing *m_sharing = nullptr;
    QAction *m_termShareAct = nullptr, *m_termCtlAct = nullptr, *m_termStopAct = nullptr;

    ChatView *m_chat = nullptr;
    QStackedWidget *m_pages = nullptr; // accueil (conversation vierge), puis une vue par conversation
    QWidget *m_home = nullptr;
    QWidget *m_sidebar = nullptr;
    QWidget *m_main = nullptr;          // la conversation affichée : barre du haut, pages, saisie
    QStackedWidget *m_screens = nullptr; // téléphone : la liste (m_sidebar) ou la conversation (m_main)
    const bool m_phone;
    QListWidget *m_convList = nullptr;
    QToolButton *m_sidebarButton = nullptr;
    QToolButton *m_moreButton = nullptr, *m_addButton = nullptr; // « ⋮ », « + »
    QToolButton *m_appsButton = nullptr; // 🧩 : les jeux et les apps, intégrés puis installés
    Apps::Library *m_library = nullptr;  // jeux installés, pour toutes les conversations
    bool m_sidebarWanted = true; // choix de l'utilisateur (la colonne se replie d'elle-même si c'est étroit)
    Composer *m_input = nullptr;
    std::unique_ptr<SpellChecker> m_spell;
    MentionCompleter *m_mentions = nullptr;
    QWidget *m_appBar = nullptr; // une app que d'autres utilisent et que nous n'avons pas
    QLabel *m_appLabel = nullptr;
    QPushButton *m_appButton = nullptr;
    QWidget *m_replyBar = nullptr;
    QLabel *m_replyLabel = nullptr;
    QString m_replyTo; // identifiant du message cité par le message en cours d'écriture
    QString m_editId;  // ou identifiant du message en cours de modification
    QToolButton *m_attachButton = nullptr;
    QWidget *m_imageBar = nullptr;
    QLabel *m_imagePreview = nullptr, *m_imageInfo = nullptr;
    QByteArray m_pendingImage; // JPEG prêt à partir avec le prochain message
    QString m_pendingFile;     // ou fichier à joindre (chemin)
    QWidget *m_searchBar = nullptr;
    QLineEdit *m_searchEdit = nullptr;
    QLabel *m_searchCount = nullptr;
    QToolButton *m_sendButton = nullptr;
    QLabel *m_title = nullptr, *m_subtitle = nullptr;
    QLabel *m_titleAvatar = nullptr; // avatar de la conversation affichée
    static constexpr int ConvAvatarSide = 36, TitleAvatarSide = 40;

    QSystemTrayIcon *m_tray = nullptr; // Linux / Windows
    Notifier *m_notifier = nullptr;
    bool m_hideOnClose = false;        // la croix masque la fenêtre au lieu de quitter
};
