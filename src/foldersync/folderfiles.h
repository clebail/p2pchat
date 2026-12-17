#pragma once
#include "folderindex.h"

#include <QFileInfo>
#include <QString>

// Ce que la synchronisation de dossiers fait sur le disque quand elle applique un changement venu d'un autre poste
// (cf. syncengine.h) : jamais au travers d'un lien, et sans rien perdre.
//
// Rien n'est effacé ni écrasé : un fichier supprimé ou remplacé par un autre poste est mis de côté dans
// .p2pchat-versions, à la racine du dossier, sous son chemin, avec la date (« notes~20261218-143000.txt »), et
// effacé de là au bout de 30 jours. En cas de conflit (le fichier modifié des deux côtés), la version perdante est
// gardée à côté, sous un autre nom : « notes.sync-conflict-20261218-143000-<poste>.txt » (la date de sa
// modification, et le poste qui l'a faite), et se synchronise comme un nouveau fichier.
//
// Un fichier reçu est écrit dans .p2pchat-tmp, à la racine du dossier, puis mis à sa place quand tous ses morceaux
// sont là et vérifiés : jamais un fichier à moitié écrit sous son nom.
namespace FolderSync {

inline constexpr char VersionsDirName[] = ".p2pchat-versions";
inline constexpr char TempDirName[] = ".p2pchat-tmp";
constexpr int KeptVersionsDays = 30;

// Lien symbolique (ou jonction NTFS) : jamais suivi
bool isLink(const QFileInfo &info);

// Le chemin complet d'un chemin du dossier
QString diskPath(const QString &root, const QString &path);

// Le fichier sur le disque est-il celui que dit l'entrée (même taille, même date) ? Sans entrée, ou supprimée : il
// ne doit pas y en avoir. Un fichier changé depuis le dernier parcours ne doit pas être remplacé sans être vu
bool matchesDisk(const QString &root, const QString &path, const FileEntry *entry);

// Le dossier qui recevra ce chemin, créé au besoin : chaque élément doit être un vrai dossier, sous ce nom exact
// (pas un lien, pas un fichier, pas le même nom à la casse près), et le résultat bien dans la racine. Rend son
// chemin complet, ou vide (why : la raison)
QString prepareParent(const QString &root, const QString &path, QString *why = nullptr);

// Un autre nom, à la casse près, existe-t-il déjà à cet endroit (système insensible à la casse) ?
bool existsWithOtherCase(const QString &root, const QString &path);

// Le nom de la copie en conflit d'un fichier modifié par device à modifiedMs (dans le même dossier, valable pour
// checkPath, et libre sur le disque)
QString conflictPath(const QString &root, const QString &path, qint64 modifiedMs, const QString &device);

// Met le fichier de côté (.p2pchat-versions) ; un fichier absent : rien à faire. false : impossible (why)
bool keepVersion(const QString &root, const QString &path, qint64 nowMs, QString *why = nullptr);
// Efface les versions gardées depuis plus de KeptVersionsDays jours ; rend leur nombre
int pruneVersions(const QString &root, qint64 nowMs);

// Après une suppression : les dossiers devenus vides, jusqu'à la racine (exclue)
void removeEmptyParents(const QString &root, const QString &path);

// Le dossier des fichiers en cours de réception (créé au besoin), et son nettoyage (au démarrage)
QString tempDir(const QString &root);
void clearTemp(const QString &root);

} // namespace FolderSync
