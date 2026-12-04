#pragma once
#include <QByteArray>
#include <QString>

class QTextStream;

namespace Apps {

// Les paquets d'application en ligne de commande (cf. package.h, main.cpp), sans interface : ce qu'ils disent va
// dans out, les erreurs dans err ; ils rendent le code de sortie (0 : réussi, 1 : refusé)
namespace PackageTool {

// p2pchat --check-app <fichier.p2papp> : vérifie un paquet et le décrit (nom, version, empreinte, auteur, taille)
int check(const QString &path, QTextStream &out, QTextStream &err);
// p2pchat --pack-app <dossier> <fichier.p2papp> : empaquette un dossier (manifest.json, app.js, assets/), signé par
// personSeed (la clé de personne du profil, cf. GroupStore::personSeed)
int pack(const QString &dir, const QString &path, const QByteArray &personSeed, QTextStream &out, QTextStream &err);

} // namespace PackageTool
} // namespace Apps
