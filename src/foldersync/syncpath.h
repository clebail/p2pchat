#pragma once
#include <QCoreApplication>
#include <QString>

// Chemins d'un dossier synchronisé (cf. folderindex.h). Un chemin est relatif à la racine du dossier, en forme
// canonique : composé de caractères Unicode normalisés (NFC : macOS écrit les accents décomposés), séparé par « / ».
//
// Un chemin reçu d'un autre poste ne doit rien pouvoir atteindre hors du dossier, ni écraser ce que le dossier ne
// montre pas : il est vérifié avant tout usage, et ce qui ne serait pas valable sur tous les systèmes (noms interdits
// sous Windows, par exemple) est refusé partout, pour que tous les postes gardent le même contenu.
namespace FolderSync {

// Textes du module (raisons de refus, erreurs), à montrer : Texts::tr
class Texts
{
    Q_DECLARE_TR_FUNCTIONS(FolderSync::Texts) // même contexte que celui que lupdate lui donne
};

constexpr int MaxPathBytes = 1024; // en UTF-8
constexpr int MaxNameBytes = 255;  // un élément du chemin, en UTF-8 (limite des systèmes de fichiers courants)
constexpr int MaxDepth = 64;

// Préfixe réservé à P2P Chat (marque du dossier, versions gardées, fichiers temporaires, exclusions) : jamais
// synchronisé, à n'importe quel niveau, quelle que soit la casse
inline constexpr char InternalPrefix[] = ".p2pchat-";

// Forme canonique d'un chemin relatif, ou vide s'il est refusé (why : la raison, à montrer)
QString checkPath(const QString &path, QString *why = nullptr);

// Clé du chemin pour un système insensible à la casse (Windows, macOS) : deux chemins de même clé s'y écraseraient
QString foldedPath(const QString &path);

// Un élément du chemin commence-t-il par le préfixe réservé ?
bool isInternal(const QString &path);

} // namespace FolderSync
