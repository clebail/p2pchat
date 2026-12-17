#pragma once
#include "versionvector.h"

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>

#include <optional>

// Synchronisation de dossiers entre postes (à la manière de Syncthing) : l'index d'un dossier, vu par un poste.
//
// Un dossier est désigné par un identifiant aléatoire, le même sur tous les postes qui le partagent ; chacun le
// range où il veut. L'index dit, pour chaque fichier : son chemin (cf. syncpath.h), sa taille, sa date de
// modification, les empreintes SHA-256 de ses morceaux de BlockBytes octets, l'empreinte de cette liste (blocksHash)
// et sa version (cf. versionvector.h). Un fichier supprimé y reste, marqué supprimé, pour que la suppression se
// propage.
//
// Chaque changement reçoit un numéro (sequence), croissant pour ce poste : un autre poste qui connaît l'index
// jusqu'au numéro n n'a besoin que des entrées de numéro supérieur (since). Les numéros valent pour une époque
// (epoch, tirée au hasard à la création de l'index) : un index recréé repart de zéro sous une autre époque, et les
// autres postes savent qu'ils doivent tout reprendre.
//
// Un poste garde aussi l'index de chacun des autres postes du dossier, tel qu'ils l'annoncent (recordRemote). Les
// listes d'empreintes n'y sont pas : elles font jusqu'à 1 Mo pour un fichier de quelques Go, et ne sont demandées
// que pour un fichier à récupérer (cf. syncengine.h) ; l'empreinte de la liste suffit à la vérifier.
//
// Les postes sont désignés par un identifiant (l'adresse de leur poste), jamais par la personne : le même index peut
// servir entre les postes d'une personne ou entre plusieurs personnes.
//
// Rangement : un fichier JSON, chiffré avec la clé des données au repos quand il y en a une (Crypto::seal, lié à
// l'identifiant du dossier), lisible par l'utilisateur seul.
namespace FolderSync {

constexpr int BlockBytes = 160 * 1024; // comme Files::ChunkBytes : un morceau par trame
constexpr int MaxEntries = 100000;     // fichiers d'un dossier, supprimés compris
constexpr qint64 MaxFileBytes = qint64(1) << 40;
constexpr int FolderIdBytes = 16;
constexpr int EpochBytes = 8;

struct FileEntry
{
    QString path;
    qint64 size = 0;
    qint64 modifiedMs = 0;
    bool deleted = false;
    Version version;
    quint64 sequence = 0;     // numéro du dernier changement, chez le poste dont c'est l'index
    QList<QByteArray> blocks; // SHA-256 de chaque morceau (aucun pour un fichier vide ou supprimé ; pas connues
                              // dans l'index d'un autre poste)
    QByteArray blocksHash;    // SHA-256 de la liste (vide pour un fichier supprimé)

    // Même contenu (pas forcément la même date)
    bool sameContent(const FileEntry &other) const
    {
        return deleted == other.deleted && size == other.size && blocksHash == other.blocksHash;
    }

    static int blockCount(qint64 size) { return int((size + BlockBytes - 1) / BlockBytes); }
    static QByteArray hashOf(const QList<QByteArray> &blocks);

    // withBlocks : la liste des empreintes (l'index de ce poste, sur le disque) ; sinon son empreinte seule (ce qu'on
    // annonce aux autres postes)
    QJsonObject toJson(bool withBlocks = true) const;
    // Vérifiée : chemin canonique, taille, empreintes (et liste conforme à son empreinte), version ; nullopt sinon
    // (why : la raison)
    static std::optional<FileEntry> fromJson(const QJsonObject &o, QString *why = nullptr);
};

class Index
{
public:
    // epoch vide : une nouvelle (index créé ici)
    Index(const QString &folderId, const QString &device, const QString &epoch = {});

    static QString newFolderId(); // aléatoire, en hexadécimal
    static bool isFolderId(const QString &id);
    static bool isEpoch(const QString &epoch);

    QString folderId() const { return m_folderId; }
    QString device() const { return m_device; } // le poste dont c'est l'index
    QString epoch() const { return m_epoch; }
    quint64 sequence() const { return m_sequence; } // numéro du dernier changement
    int size() const { return int(m_entries.size()); }

    const FileEntry *entry(const QString &path) const;
    QList<FileEntry> entries() const;                         // par chemin
    QList<FileEntry> since(quint64 sequence, int max) const; // changements après ce numéro, dans l'ordre

    // Changement trouvé sur ce poste (cf. Scanner) : sa version avance pour ce poste, et il reçoit un nouveau
    // numéro. Le même contenu à une autre date : la date seule change (rien à annoncer). false : index plein
    bool recordLocal(const FileEntry &found, qint64 nowMs);
    bool recordDeleted(const QString &path, qint64 nowMs);

    // Changement venu d'un autre poste, appliqué ici (récupéré, supprimé, ou la même chose de part et d'autre) : il
    // garde sa version (sans avancer pour ce poste) et reçoit un nouveau numéro. false : index plein
    bool recordReceived(const FileEntry &applied);

    // Index d'un autre poste : l'entrée telle qu'il l'annonce (sa version, son numéro). false : index plein
    bool recordRemote(const FileEntry &announced);
    // Index d'un autre poste, recréé de son côté : tout est à reprendre
    void reset(const QString &epoch);

    QByteArray toJson() const;
    static std::optional<Index> fromJson(const QByteArray &json, QString *why = nullptr);
    // key vide : en clair. Un index en clair est relu même avec une clé (chiffré à l'écriture suivante)
    bool save(const QString &file, const QByteArray &key) const;
    // L'index du dossier folderId (chiffré, il y est lié : déplacé sous un autre dossier, il n'est plus lisible)
    static std::optional<Index> load(const QString &file, const QString &folderId, const QByteArray &key,
                                     QString *why = nullptr);

private:
    void put(const FileEntry &e);

    QString m_folderId, m_device, m_epoch;
    quint64 m_sequence = 0;
    QHash<QString, FileEntry> m_entries;
    QMap<quint64, QString> m_bySequence; // numéro -> chemin (since, sans tout trier)
};

} // namespace FolderSync
