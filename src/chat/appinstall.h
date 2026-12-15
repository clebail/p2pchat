#pragma once
#include "package.h"

#include <QDialog>

#include <functional>
#include <optional>

class QListWidget;
class QPushButton;
namespace Apps {
class Library;
}

// Installer une application reçue (fichier .p2papp, cf. Apps::Library) : ce qu'elle est, qui l'a signée, ce qu'elle
// remplace, ce qu'elle peut faire (rien hors de son bac à sable). author : le nom de son auteur parmi les membres de la
// conversation (« vous » pour nous), vide s'il n'en fait pas partie.
class AppInstallDialog : public QDialog
{
    Q_OBJECT
public:
    // otherAuthors : les noms de ceux qui ont signé le même contenu (cf. AppSharing::otherAuthors)
    AppInstallDialog(const Apps::Package &package, const QString &author,
                      const std::optional<Apps::Package> &replaced, const QStringList &otherAuthors = {},
                      QWidget *parent = nullptr);

    // Le texte montré (texte brut), pour les tests
    static QString describe(const Apps::Package &package, const QString &author,
                            const std::optional<Apps::Package> &replaced, const QStringList &otherAuthors = {});
    static QString groupedFingerprint(const QString &fingerprint); // « 5f4d ce81 … », plus facile à comparer
};

// Les applications installées sur ce poste : en installer une depuis un fichier, le partager dans la conversation affichée,
// le désinstaller
class InstalledAppsDialog : public QDialog
{
    Q_OBJECT
public:
    InstalledAppsDialog(Apps::Library &library, std::function<void()> installFromFile,
                         std::function<void(const QString &id)> share, QWidget *parent = nullptr);

    QListWidget *list() const { return m_list; }

private:
    void refresh();

    Apps::Library &m_library;
    QListWidget *m_list;
    QPushButton *m_share, *m_uninstall;
};
