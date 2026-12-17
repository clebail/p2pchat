#pragma once
#include "folderindex.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

namespace FolderSync {

class IgnoreRules;

// Ce qui a changé dans un dossier synchronisé depuis son index (cf. folderindex.h).
//
// Le scanner parcourt le dossier et compare chaque fichier à son entrée : même taille et même date, il n'est pas
// relu ; sinon, il est relu morceau par morceau pour en calculer les empreintes. Il peut tourner dans n'importe quel
// fil : il ne touche ni à l'index ni au dossier (apply se charge de l'index, dans le fil de l'index).
// Comme Syncthing, il se fie à la date : un fichier réécrit à la même taille dans le même tic de l'horloge des
// fichiers (quelques millisecondes sous Linux) que son entrée n'est vu qu'à son changement suivant.
//
// Prudence avant tout : un fichier qu'on n'a pas vu n'est annoncé supprimé que si tout le dossier a été parcouru.
// Un dossier démonté (clé USB, disque réseau) ressemblerait sinon à un dossier vidé, et la suppression gagnerait les
// autres postes : la racine porte une marque (MarkerName, posée par prepare), sans laquelle rien n'est parcouru.
// Pour la même raison, rien n'est annoncé supprimé sous un dossier illisible.
//
// Ne sont pas synchronisés, et sont signalés (refused) : les liens symboliques (ni suivis, ni copiés), les fichiers
// spéciaux, les noms refusés par checkPath, et deux noms qui ne diffèrent que par la casse (ils s'écraseraient sous
// Windows et macOS : le premier connu de l'index est gardé, sinon le premier dans l'ordre alphabétique). Les dossiers
// vides ne sont pas synchronisés.
inline constexpr char MarkerName[] = ".p2pchat-folder";

struct Refusal
{
    QString path; // tel que trouvé sur le disque
    QString reason;
};

struct ScanResult
{
    QString error;            // rien n'a été parcouru (dossier introuvable, sans marque…)
    bool complete = true;     // tout le dossier a été parcouru (pas annulé, pas trop de fichiers)
    QList<FileEntry> changed; // nouveaux ou modifiés : chemin, taille, date, morceaux (version : cf. apply)
    QStringList deleted;      // connus de l'index, plus là
    QList<Refusal> refused;
    QStringList busy;         // modifiés pendant la lecture : au prochain passage
    QStringList dirs;         // dossiers parcourus (la racine : ""), pour les surveiller
    int files = 0;            // fichiers vus
    qint64 hashedBytes = 0;   // relus
};

class Scanner
{
public:
    // Prépare la racine d'un nouveau dossier synchronisé : créée au besoin, et marquée. false : impossible
    static bool prepare(const QString &root, QString *error = nullptr);

    // cancelled : demandé entre deux fichiers et entre deux morceaux ; vrai : on s'arrête (incomplet)
    static ScanResult scan(const QString &root, const Index &index, const IgnoreRules &rules,
                           const std::function<bool()> &cancelled = {});

    // Les changements trouvés, dans l'index (cf. Index::recordLocal). false : index plein, le reste est ignoré
    static bool apply(Index &index, const ScanResult &result, qint64 nowMs);
};

} // namespace FolderSync
