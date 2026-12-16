#pragma once
#include <QBitArray>
#include <QByteArray>
#include <QCoreApplication>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <optional>
#include <utility>

class QFile;

// Fichiers joints aux messages : découpage, empreintes, stockage, reprise des téléchargements.
//
// Un fichier est désigné par l'empreinte SHA-256 de son contenu. Il est découpé en morceaux de
// ChunkBytes octets, chacun avec sa propre empreinte : l'annonce signée par l'auteur (FileInfo) permet de
// vérifier chaque morceau dès son arrivée, quel que soit le membre qui l'a fourni.
//
// Rangement : <dossier>/<nom> (fichier complet), <nom>.part (en cours) et <nom>.json (fiche et morceaux reçus),
// lisibles par nous seuls.
//   - Coffre ouvert (clé, cf. vault.h) : <nom> est tiré de l'empreinte par la clé (32 caractères hexadécimaux), la
//     fiche est chiffrée entière, et chaque morceau à part (ChaCha20-Poly1305, lié au fichier et à sa place), à la
//     position index × (ChunkBytes + 28).
//   - Sinon, ou fichiers d'avant le coffre : <nom> est l'empreinte, tout est en clair. Ces anciens fichiers restent
//     lisibles ; legacyFiles et les « SealJob » les chiffrent, hors du fil principal.
namespace Files {

constexpr qint64 MaxFileBytes = 100LL * 1024 * 1024;           // 100 Mo
constexpr int ChunkBytes = 160 * 1024; // en base64 (×4/3) + JSON : 214 Ko, dans une trame de 256 Ko
constexpr qint64 AutoDownloadBytes = 2LL * 1024 * 1024;         // téléchargés sans demander
constexpr qint64 RetentionMs = 30LL * 24 * 3600 * 1000;         // comme la synchronisation des messages
constexpr qint64 FreeSpaceMarginBytes = 50LL * 1024 * 1024;     // place gardée libre sur le disque

// Nom affichable et enregistrable sans risque : ni dossier (« ../ »), ni caractère interdit, ni nom réservé
QString sanitizeName(const QString &name);
// Pas d'un type courant et sûr (image, document, son, vidéo, archive) : peut-être un programme, un script ou un
// raccourci ; avertir avant de l'ouvrir
bool isRisky(const QString &name);
// Dossier à nous seuls : créé au besoin, ses droits réduits à nous ; false s'il n'en est pas un (lien, fichier) ou
// appartient à un autre ou reste accessible à d'autres (Unix)
bool makePrivateDir(const QString &path);
// Marque « téléchargé d'Internet » : le système avertit ou protège à l'ouverture (Windows : SmartScreen, mode
// protégé d'Office ; macOS : Gatekeeper). Rien sous Linux (pas d'équivalent répandu)
void markFromInternet(const QString &path);
// « 850 Ko », « 2,3 Mo »
QString formatSize(qint64 bytes);

// Fiche d'un fichier, telle qu'annoncée (et signée) par son auteur
struct FileInfo
{
    QString name;
    qint64 size = 0;
    QString mime;
    QByteArray sha256;             // du fichier entier (32 octets)
    QList<QByteArray> chunkHashes; // SHA-256 de chaque morceau

    QString id() const { return QString::fromLatin1(sha256.toHex()); }
    int chunkCount() const { return int(chunkHashes.size()); }
    bool sameContent(const FileInfo &o) const { return size == o.size && chunkHashes == o.chunkHashes; }
    qint64 chunkSize(int index) const;
    static int expectedChunks(qint64 size);

    QJsonObject toJson() const;
    // Fiche reçue d'un autre membre : tout est vérifié (tailles, nombre et longueur des empreintes, nom)
    static std::optional<FileInfo> fromJson(const QJsonObject &o);
};

class FileStore
{
    Q_DECLARE_TR_FUNCTIONS(Files::FileStore) // même contexte que celui que lupdate lui donne

public:
    // key : clé des fichiers (Vault::key("files")) ; vide : en clair
    explicit FileStore(const QString &dir, const QByteArray &key = {});

    QString dir() const { return m_dir; }
    bool sealed() const { return !m_key.isEmpty(); }

    // Envoi : copie le fichier dans le magasin et calcule ses empreintes ; nullopt (et message) si impossible
    std::optional<FileInfo> import(const QString &path, QString *error = nullptr);

    bool has(const QString &id) const;   // complet
    // Copie en clair d'un fichier complet (ouvrir, enregistrer sous…)
    bool exportTo(const QString &id, const QString &destination, QString *error = nullptr) const;
    std::optional<FileInfo> info(const QString &id) const; // fiche d'un fichier connu (complet ou en cours)
    QStringList complete() const;        // identifiants des fichiers complets

    // Réception
    bool begin(const FileInfo &info, QString *error = nullptr); // prépare le téléchargement (place libre vérifiée, rien de réservé)
    QBitArray received(const QString &id) const;                // morceaux déjà reçus (vide si inconnu)
    // Même fichier, autre fiche : l'empreinte annoncée ne prouve pas celles des morceaux (cf. GroupNode, fiches
    // contradictoires). Garde les morceaux reçus communs aux deux
    bool changeSheet(const FileInfo &info);
    // FalseSheet : tous les morceaux sont ceux de la fiche, mais pas l'empreinte du fichier ; tout est effacé
    enum class ChunkResult { Accepted, Duplicate, Rejected, Completed, Unknown, FalseSheet };
    ChunkResult writeChunk(const QString &id, int index, const QByteArray &data);
    // Morceau à fournir à un autre membre (fichier complet, ou morceau déjà reçu) ; vide sinon
    QByteArray readChunk(const QString &id, int index) const;

    // Anciens fichiers complets en clair, à chiffrer (coffre ouvert) : sealJob prépare (fil principal), runSealJob
    // chiffre dans un fichier temporaire (n'importe quel fil), commitSealJob le met en place (fil principal) si
    // l'ancien est toujours là
    struct SealJob
    {
        QString id, source, dir;
        FileInfo info;
        QByteArray key;
    };
    QStringList legacyFiles() const;
    SealJob sealJob(const QString &id) const; // id vide : rien à faire
    static QString runSealJob(const SealJob &job); // chemin du fichier chiffré, vide si échec
    bool commitSealJob(const SealJob &job, const QString &sealedPath);

    void remove(const QString &id);
    // Fichiers (complets ou en cours) plus vieux que maxAgeMs, d'après leur dernière modification
    int cleanup(qint64 nowMs, qint64 maxAgeMs = RetentionMs);
    void clear();

private:
    // Où et comment un fichier est rangé
    struct Layout
    {
        bool sealed = false;
        QString base; // chemin sans suffixe
        QString file() const { return base; }
        QString part() const { return base + QStringLiteral(".part"); }
        QString meta() const { return base + QStringLiteral(".json"); }
    };
    QString diskName(const QString &id) const;
    Layout layout(const QString &id) const;
    static qint64 chunkOffset(const Layout &l, int index);
    static qint64 storedSize(const Layout &l, const FileInfo &info);
    bool writeStoredChunk(QFile &file, const Layout &l, const FileInfo &info, int index, const QByteArray &data) const;
    QByteArray readStoredChunk(QFile &file, const Layout &l, const FileInfo &info, int index) const;
    bool saveMeta(const Layout &l, const FileInfo &info, const QBitArray &received) const;
    std::optional<std::pair<FileInfo, QBitArray>> readMeta(const QString &path, bool sealedMeta) const;
    bool loadMeta(const QString &id, FileInfo *info, QBitArray *received) const;
    static bool validId(const QString &id);

    QString m_dir;
    QByteArray m_key, m_nameKey;
};

} // namespace Files
