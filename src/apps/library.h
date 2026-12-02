#pragma once
#include "package.h"

#include <QList>
#include <QObject>

#include <optional>

namespace Apps {

// Les jeux installés sur ce poste (cf. GAME_PLATFORM.md, « Packages »), pour toutes les conversations : un fichier
// .p2papp par jeu, tel qu'il a été reçu (cf. Package::fromArchive), dans un dossier de l'application. Chaque
// fichier est vérifié de nouveau au chargement : un fichier abîmé ou modifié sur le disque est ignoré.
// Une seule version par jeu (identifiant du manifeste) : installer une autre version remplace la précédente.
// Les identifiants des jeux intégrés sont réservés.
class Library : public QObject
{
    Q_OBJECT
public:
    explicit Library(const QString &dir, QObject *parent = nullptr);

    QString dir() const { return m_dir; }
    QList<Package> installed() const { return m_packages; } // par nom
    std::optional<Package> find(const QString &id) const;
    // Ce que deviendrait l'installation de cette archive : le paquet, ou nullopt et la raison (illisible, signature,
    // identifiant d'un jeu intégré). replaced : la version installée qu'elle remplacerait
    std::optional<Package> check(const QByteArray &archive, QString *error = nullptr,
                                 std::optional<Package> *replaced = nullptr) const;
    std::optional<Package> install(const QByteArray &archive, QString *error = nullptr);
    bool uninstall(const QString &id);
    QByteArray archive(const QString &id) const; // le fichier .p2papp d'un jeu installé (pour le partager)

signals:
    void changed();

private:
    void load();
    QString pathOf(const QString &id) const;

    QString m_dir;
    QList<Package> m_packages;
};

} // namespace Apps
