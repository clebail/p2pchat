#pragma once
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>

// Un dossier synchronisé, tel que ce poste le range (cf. syncengine.h) : son identifiant (le même partout), son nom,
// où il est ici, son type, et les postes avec qui il est partagé.
namespace FolderSync {

constexpr int MaxFolders = 100;
constexpr int MaxFolderDevices = 16; // un hello (100 dossiers de 16 postes) tient alors dans une trame
constexpr int MaxLabelLength = 100;

enum class FolderType {
    SendReceive, // envoi et réception
    SendOnly,    // envoi seul : les changements des autres ne sont pas appliqués ici
    ReceiveOnly, // réception seule : les changements faits ici ne sont pas annoncés
};

struct Folder
{
    QString id;
    QString label;
    QString root; // chemin complet, sur ce poste
    FolderType type = FolderType::SendReceive;
    QStringList devices; // postes avec qui il est partagé (sans nous)
    bool paused = false;

    QJsonObject toJson() const;
    static std::optional<Folder> fromJson(const QJsonObject &o);
};

// Nom d'un dossier venu d'un autre poste : sans caractères de contrôle ni de sens d'écriture, et pas trop long
QString cleanLabel(const QString &label);

} // namespace FolderSync
