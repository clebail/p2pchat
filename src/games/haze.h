#pragma once
#include <QByteArray>
#include <QDate>
#include <QVector>
#include <QString>

// Haze (« Hamilton maze ») : le puzzle du jour, le même pour tous les membres d'une conversation.
//
// Une grille carrée, quelques cases numérotées 1, 2, … K, et parfois des murs entre deux cases voisines. Il faut
// tracer un seul chemin, de case en case voisine (pas en diagonale, pas à travers un mur), qui passe une fois par
// chaque case, part du 1, touche les numéros dans l'ordre et finit sur le K.
//
// La grille est tirée de la date (UTC) et de l'identifiant de la conversation : chacun la calcule chez lui, sans rien
// échanger. Tout doit donc donner exactement le même résultat sous Linux, macOS et Windows : générateur maison
// (Random), aucun std::*_distribution (différents d'une bibliothèque standard à l'autre), aucun ordre de QHash.
//
// Le générateur garantit une solution unique, mais toute solution valable est acceptée (isSolution).
namespace Haze {

constexpr int DefaultSize = 6;

// Générateur pseudo-aléatoire (SplitMix64) : mêmes nombres partout pour une même graine
class Random
{
public:
    explicit Random(quint64 seed) : m_state(seed) {}
    quint64 next();
    int below(int n); // uniforme dans [0, n), n > 0 (sans biais : tirages rejetés)

private:
    quint64 m_state;
};

struct Puzzle
{
    int size = 0;
    QVector<int> numbers;    // case (ligne × size + colonne) -> numéro (0 : aucun)
    QVector<bool> wallRight; // mur entre la case et sa voisine de droite
    QVector<bool> wallDown;  // mur entre la case et sa voisine du dessous
    QVector<int> solution;   // le chemin tiré à la génération (cases dans l'ordre)

    int cells() const { return size * size; }
    int lastNumber() const;
    bool isOpen(int a, int b) const; // voisines, sans mur entre elles
    QVector<int> neighbours(int cell) const; // voisines accessibles, dans un ordre fixe (haut, gauche, droite, bas)
    // Forme texte, pour les tests et le débogage : une ligne par rangée, « . » ou le numéro, « | » et « _ » pour les murs
    QString toString() const;
};

// Graine de la grille du jour d'une conversation
quint64 seedFor(const QString &groupId, const QDate &dayUtc);
// Grille tirée de cette graine : solution unique, numéros réduits au nécessaire
Puzzle generate(quint64 seed, int size = DefaultSize);
// Le chemin est-il une solution (toutes les cases une fois, pas à pas, sans mur, numéros dans l'ordre, du 1 au K) ?
bool isSolution(const Puzzle &puzzle, const QVector<int> &path);
// Nombre de solutions, compté jusqu'à limit ; -1 si la recherche dépasse budget nœuds (grille trop ouverte)
int countSolutions(const Puzzle &puzzle, int limit = 2, int budget = 200000);

} // namespace Haze
