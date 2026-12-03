#pragma once
#include <QByteArray>
#include <QHash>
#include <QJsonValue>
#include <QMap>
#include <QString>
#include <QStringList>

#include <optional>

namespace Apps {

// Un jeu en paquet (cf. APP_PLATFORM.md, « Packages ») : manifest.json, app.js (cf. script.h) et ses ressources (assets/).
// Les paquets intégrés sont dans les ressources de l'application (":/apps/<id>", cf. packages.qrc) ; les autres
// circulent en fichiers .p2papp, signés par leur auteur (cf. pack, fromArchive).
//   manifest.json : {"id", "name", "version", "api", "icon", "kind", "description", "dictionary" (facultatif : la
//   langue du dictionnaire de ctx.isWord, « fr »…)} ; name et description : un texte, ou un texte par langue
//   ({"fr": "Démineur", "en": "Minesweeper"}, cf. localized)
//   id : celui des enregistrements ("gm" : 32 caractères au plus, a-z 0-9 -) ; api : version du contrat de paquet
struct Package
{
    static constexpr int Api = 1; // version du contrat que cette application sait faire tourner
    // Limites d'un paquet (archive comprise) : de quoi passer comme un fichier dans une conversation
    static constexpr qint64 MaxBytes = 2 * 1024 * 1024; // contenu des fichiers, décodé
    static constexpr int MaxFiles = 64;
    // Un fichier .p2papp : le contenu en base64 (un tiers de plus) et le reste du JSON
    static constexpr qint64 MaxArchiveBytes = MaxBytes * 4 / 3 + 64 * 1024;

    QString id, name, icon, kind, description;
    QString dictionary; // langue (« fr ») ; vide : ctx.isWord toujours vrai
    int version = 0, api = 0;
    QString source;                    // app.js
    QHash<QString, QByteArray> assets; // nom (dans assets/) -> contenu
    // Paquet signé (fromArchive) : son empreinte (SHA-256 du contenu, en hexadécimal) et la clé Ed25519 de son
    // auteur (la personne, commune à ses postes liés) ; vides pour un paquet intégré ou lu dans un dossier
    QString fingerprint;
    QByteArray author;
    qint64 size = 0; // octets de contenu

    // nullopt (et la raison) : manifeste illisible ou incomplet, api trop récente, app.js absent, fichier en trop
    // files : chemin dans le paquet ("manifest.json", "app.js", "assets/<nom>") -> contenu
    static std::optional<Package> fromFiles(const QMap<QString, QByteArray> &files, QString *error = nullptr);
    static std::optional<Package> fromDirectory(const QString &dir, QString *error = nullptr);
    static std::optional<Package> builtIn(const QString &id, QString *error = nullptr); // ":/apps/<id>"
    // Le texte d'un champ traduit du manifeste : un texte tel quel ; un objet {"<langue>": texte} : celui de language
    // (la langue de l'interface, prise à la lecture du paquet), sinon l'anglais, sinon le premier code dans l'ordre
    // alphabétique ; vide si aucun ne convient
    static QString localized(const QJsonValue &value, const QString &language);
    // Un texte du paquet tel qu'il s'affiche (nom, icône, description, chemins cités dans une erreur) : sans caractère
    // de contrôle ni de mise en forme bidirectionnelle (qui retourneraient le texte affiché autour : un nom qui
    // déguise l'auteur ou l'empreinte, des séquences d'échappement dans un terminal), les retours à la ligne et
    // espaces répétés réduits à une espace, coupé à max caractères sans couper un caractère en deux
    static QString displayText(const QString &text, int max);
    static bool isId(const QString &id); // 1 à 32 caractères a-z 0-9 -
    static QStringList builtInIds(); // triés
    // Enregistrements de la plateforme elle-même (demandes et offres d'apps, cf. appsharing.h) : identifiant
    // qu'aucun paquet ne peut prendre
    static constexpr char PlatformId[] = "apps";
    static QStringList reservedIds(); // builtInIds et PlatformId

    // Les fichiers d'un dossier de paquet, tels qu'ils seraient empaquetés (vide : dossier illisible, cf. error)
    static QMap<QString, QByteArray> filesOf(const QString &dir, QString *error = nullptr);
    // Empreinte du contenu : SHA-256 de ses fichiers, triés par chemin, chaque chemin et chaque contenu précédé de
    // sa longueur (cf. Crypto::pack) ; ne dépend ni de l'ordre ni de l'encodage de l'archive
    static QString fingerprintOf(const QMap<QString, QByteArray> &files);
    // Fichier .p2papp : {"format": 1, "files": {chemin: base64}, "author": clé, "signature"} (JSON), signé par
    // personSeed (cf. GroupStore::personSeed) ; vide si le paquet n'est pas valable (cf. error)
    static QByteArray pack(const QMap<QString, QByteArray> &files, const QByteArray &personSeed,
                           QString *error = nullptr);
    // Un fichier .p2papp vérifié : format, taille, signature de son auteur, puis le paquet lui-même
    static std::optional<Package> fromArchive(const QByteArray &archive, QString *error = nullptr);
};

} // namespace Apps
