#pragma once
#include "folderconfig.h"

#include <QDialog>
#include <QStringList>

#include <functional>

class QLabel;
class QListWidget;
class QPushButton;
class QTimer;
class QWidget;

namespace FolderSync {

class Engine;
struct Offer;

// Les dossiers synchronisés entre nos postes (⋮ → Mes postes → Dossiers synchronisés…, cf. syncengine.h) :
//   - les dossiers proposés par nos autres postes : accepter (en choisissant où le ranger ici, et son type) ou
//     refuser ;
//   - nos dossiers, avec leur état (analyse en cours, à jour, fichiers à récupérer, en échec, en pause, introuvable,
//     copies en conflit) et le détail de celui choisi (fichiers pas appliqués, copies en conflit, laissés de côté et
//     pourquoi) ;
//   - ajouter un dossier (partagé avec nos postes choisis), le partager avec un autre poste, changer son type,
//     l'ouvrir, l'analyser tout de suite, le mettre en pause, ne plus le synchroniser (les fichiers restent).
// Les noms (dossiers, chemins) venus d'un autre poste sont montrés en texte brut.
class FolderDialog : public QDialog
{
    Q_OBJECT

public:
    // Ce que la fenêtre demande à l'application : nos autres postes, leur nom, s'ils sont en ligne
    struct Hooks
    {
        std::function<QStringList()> devices;
        std::function<QString(const QString &device)> deviceName;
        std::function<bool(const QString &device)> online;
    };

    FolderDialog(Engine &engine, const Hooks &hooks, QWidget *parent = nullptr);

    static QString typeName(FolderType type);

private:
    void refresh(); // tout, d'après le moteur
    void fillOffers();
    void fillFolders();
    void showDetail();
    QString currentFolder() const;
    QStringList conflictCopies(const QString &folderId) const; // dans notre index
    QString statusOf(const Folder &folder) const;
    QString deviceName(const QString &device) const;

    void addFolder();
    void acceptOffer();
    void declineOffer();
    void editFolder();
    void openFolder();
    void scanNow();
    void togglePause();
    void removeFolder();

    Engine &m_engine;
    Hooks m_hooks;
    QLabel *m_intro = nullptr;
    QWidget *m_offerBox = nullptr;
    QListWidget *m_offers = nullptr;
    QListWidget *m_folders = nullptr;
    QLabel *m_detail = nullptr;
    QPushButton *m_edit = nullptr, *m_open = nullptr, *m_scan = nullptr, *m_pause = nullptr, *m_remove = nullptr;
    QTimer *m_refresh = nullptr; // les signaux du moteur, regroupés
};

} // namespace FolderSync
