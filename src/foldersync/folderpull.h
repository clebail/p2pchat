#pragma once
#include "folderindex.h"

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include <map>
#include <optional>

// Ce qu'un poste doit faire pour que son dossier rejoigne celui des autres (cf. syncengine.h) : le plan, calculé
// d'après son index et ceux des autres postes du dossier.
//
// Pour chaque chemin, la version globale est celle qui contient toutes les autres (cf. versionvector.h). Deux
// versions modifiées chacune de son côté (conflit) : la gagnante est, comme dans Syncthing, une modification
// plutôt qu'une suppression, puis la plus récente (date du fichier), puis, à égalité, la plus grande empreinte ; la
// même règle vaut sur tous les postes, qui arrivent au même résultat. Si notre version perd un conflit, elle est
// gardée sous un autre nom (cf. folderfiles.h) ; si elle gagne, il n'y a rien à faire ici (l'autre poste fera de
// même de son côté).
//
// La version appliquée réunit la gagnante et la nôtre : notre poste dit ainsi qu'il a vu les deux, et les autres
// postes n'y voient plus de conflit.
namespace FolderSync {

struct Action
{
    enum Kind {
        Fetch,  // récupérer le fichier (morceaux chez sources)
        Delete, // le mettre de côté (supprimé ailleurs)
        Adopt,  // même contenu des deux côtés : seule la version change
    };
    Kind kind = Fetch;
    FileEntry target;              // ce qu'il faut avoir (version : réunie avec la nôtre)
    std::optional<FileEntry> base; // notre entrée quand le plan a été fait (rien si nous ne l'avions pas)
    bool conflict = false;         // Fetch : notre version perd un conflit, gardée sous un autre nom
    QStringList sources;           // Fetch : postes connectés qui ont ce contenu
};

// La gagnante de deux versions concurrentes (cf. plus haut)
bool winsConflict(const FileEntry &a, const FileEntry &b);

// remotes : l'index de chaque autre poste du dossier ; connected : ceux qui peuvent servir des morceaux. Par chemin
QList<Action> plan(const Index &local, const std::map<QString, const Index *> &remotes,
                   const QSet<QString> &connected);

} // namespace FolderSync
