#pragma once
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

// Fichiers qu'un dossier synchronisé laisse de côté : ni annoncés aux autres postes, ni remplacés par leurs versions.
// Les règles viennent du fichier .p2pchat-ignore, à la racine du dossier (propre à ce poste, jamais synchronisé),
// puis de règles par défaut (fichiers de verrouillage et de vignettes des systèmes et des logiciels de bureau).
//
// Une règle par ligne, à la manière de .gitignore et de .stignore (Syncthing) :
//   # commentaire              ligne ignorée
//   *.log                      sans « / » : tout fichier ou dossier de ce nom, à n'importe quel niveau
//   /brouillons, docs/*.pdf    avec « / » : un chemin depuis la racine du dossier
//   cache/                     « / » à la fin : seulement un dossier
//   !important.log             « ! » : gardé (une exception aux règles suivantes)
//   (?i)thumbs.db              « (?i) » : sans tenir compte de la casse
// « * » remplace n'importe quels caractères sauf « / », « ** » aussi « / », « ? » un caractère. La première règle
// qui correspond décide ; un dossier laissé de côté l'est avec tout ce qu'il contient. Les noms réservés à P2P Chat
// (.p2pchat-*) sont toujours laissés de côté, quelles que soient les règles.
namespace FolderSync {

inline constexpr char IgnoreFileName[] = ".p2pchat-ignore";
constexpr int MaxIgnoreRules = 1000;
constexpr int MaxIgnoreLineLength = 1000;

class IgnoreRules
{
public:
    IgnoreRules(); // les règles par défaut seules
    // Règles de l'utilisateur (le contenu du fichier), suivies des règles par défaut. Lignes refusées (trop
    // longues, en trop) : invalid
    static IgnoreRules parse(const QString &text, QStringList *invalid = nullptr);
    // Celles du dossier (fichier absent : par défaut seules)
    static IgnoreRules forFolder(const QString &root, QStringList *invalid = nullptr);

    static QStringList defaults();

    // path : chemin canonique (cf. syncpath.h) ; dir : c'est un dossier
    bool ignores(const QString &path, bool dir) const;
    // Ce fichier, ou l'un de ses dossiers, est-il laissé de côté ?
    bool ignoresFile(const QString &path) const;

private:
    struct Rule
    {
        QRegularExpression pattern;
        bool keep = false;     // « ! »
        bool anchored = false; // comparé au chemin entier, sinon au dernier élément
        bool dirOnly = false;  // « / » à la fin
    };
    void add(const QString &line, QStringList *invalid);

    QList<Rule> m_rules;
};

} // namespace FolderSync
