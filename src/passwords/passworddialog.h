#pragma once
#include <QDialog>
#include <QList>
#include <QPair>

#include <functional>

class QAction;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QStackedWidget;
class QTimer;
class QToolButton;

namespace Passwords {

class Store;
struct Entry;

// Le gestionnaire de mots de passe (cf. passwordstore.h) : trois pages selon l'état du coffre
//   - créer le mot de passe maître (première fois, ou oublié) ;
//   - déverrouiller ;
//   - le coffre (le personnel, ou celui d'une conversation, au choix) : recherche, liste, détail d'une entrée
//     (identifiant, mot de passe, site et notes copiables ; le mot de passe montré à la demande), ajout, modification, suppression, import d'un fichier CSV (RoboForm…),
//     changement du mot de passe maître, verrouillage ; création du coffre partagé d'une conversation, entrée
//     déplacée d'un coffre à l'autre.
// Ce qui est copié est marqué « secret » (les historiques de presse-papiers qui le comprennent ne le gardent pas) et
// effacé du presse-papiers au bout de 30 s s'il y est encore. Sans activité pendant 5 minutes, le coffre se
// verrouille.
class PasswordDialog : public QDialog
{
    Q_OBJECT

public:
    PasswordDialog(Store &store, QWidget *parent = nullptr);

    // Ce que la fenêtre demande à l'application : noms des coffres partagés et des postes, conversations
    struct Hooks
    {
        std::function<QString(const QString &vault)> vaultName;       // nom de la conversation
        std::function<QString(const QString &onion)> deviceName;      // pseudo du membre, « votre autre poste »…
        std::function<QList<QPair<QString, QString>>()> conversations; // identifiant de groupe, nom
        std::function<void()> browserExtension;                          // installer l'extension (ordinateur)
    };
    void setHooks(const Hooks &hooks);

    static constexpr int ClipboardMs = 30 * 1000;
    static constexpr int IdleLockMs = 5 * 60 * 1000;
    static constexpr int MinMasterLength = 8;
    void setDelays(int clipboardMs, int idleLockMs); // tests

    // Copié par ce dialogue, effacé au bout de ms s'il est encore dans le presse-papiers
    static void copySecret(const QString &text, int ms);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    QWidget *buildSetupPage();
    QWidget *buildUnlockPage();
    QWidget *buildVaultPage();
    void refresh();         // page selon l'état du coffre, liste et détail
    void fillList();
    void showDetail();
    void createMaster();
    void unlock();
    void forgotten();
    void editEntry(bool fresh);
    void removeEntry();
    void importCsv();
    void changeMaster();
    void copy(const QString &text, const QString &what);
    QString currentId() const;
    QString deviceName(const QString &onion) const;
    QString vaultName(const QString &vault) const;
    QString vault() const; // le coffre affiché
    void fillVaults();
    void selectVault(const QString &vault);
    void createShared();
    void moveEntry();

    Store &m_store;
    Hooks m_hooks;
    QComboBox *m_vault = nullptr;
    QPushButton *m_moveButton = nullptr;
    QAction *m_browserAction = nullptr;
    int m_clipboardMs = ClipboardMs;
    QTimer *m_idle;
    QStackedWidget *m_pages;
    QWidget *m_setupPage, *m_unlockPage, *m_vaultPage;
    QLabel *m_setupIntro;
    QLineEdit *m_newMaster, *m_newMasterAgain, *m_master;
    QLabel *m_unlockError;
    QLineEdit *m_search;
    QListWidget *m_list;
    QLabel *m_status;
    QWidget *m_detail;
    QLabel *m_title, *m_login, *m_password, *m_url, *m_edited;
    QPlainTextEdit *m_notes;
    QToolButton *m_showPassword;
    QPushButton *m_editButton, *m_removeButton;
    bool m_forgotten = false; // page de création : après un mot de passe maître oublié
};

} // namespace Passwords
