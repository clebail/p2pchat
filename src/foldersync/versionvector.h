#pragma once
#include <QJsonObject>
#include <QMap>
#include <QString>

#include <optional>

// Vecteur de versions d'un fichier synchronisé (cf. folderindex.h) : pour chaque poste qui l'a modifié, un compteur.
// Une version en domine une autre quand elle en contient tous les changements : c'est elle qu'il faut garder. Deux
// versions dont aucune ne domine l'autre ont été modifiées chacune de son côté : c'est un conflit.
//
// Le compteur d'un poste avance au moins jusqu'à l'heure (en secondes) : un poste dont l'index a été perdu, puis
// recréé, repart plus haut que ses anciennes versions au lieu de recompter depuis 1 (comme Syncthing).
namespace FolderSync {

constexpr int MaxVersionDevices = 64;   // postes dans un vecteur, au plus
constexpr int MaxDeviceIdLength = 128; // identifiant d'un poste, au plus

class Version
{
public:
    enum Order {
        Equal,      // les mêmes changements
        Newer,      // contient tous les changements de l'autre, et d'autres
        Older,      // l'autre contient tous les nôtres, et d'autres
        Concurrent, // chacune a des changements que l'autre n'a pas : conflit
    };

    bool isEmpty() const { return m_counters.isEmpty(); }
    int size() const { return int(m_counters.size()); }
    quint64 counter(const QString &device) const { return m_counters.value(device); }

    // Modifié sur ce poste : son compteur avance d'au moins 1, et au moins jusqu'à nowSeconds
    void bump(const QString &device, quint64 nowSeconds);
    // Tous les changements des deux (le plus grand compteur de chaque poste)
    Version merged(const Version &other) const;
    Order compare(const Version &other) const;

    bool operator==(const Version &other) const { return m_counters == other.m_counters; }
    bool operator!=(const Version &other) const { return !(*this == other); }

    // Compteurs en texte décimal : un nombre JSON perd sa précision au-delà de 2^53
    QJsonObject toJson() const;
    static std::optional<Version> fromJson(const QJsonValue &value);

private:
    QMap<QString, quint64> m_counters;
};

} // namespace FolderSync
