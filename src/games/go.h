#pragma once
#include <QByteArray>
#include <QSet>
#include <QString>
#include <QVector>

// Go : les règles, sans interface ni réseau. Chaque poste rejoue la suite des coups d'une partie et doit arriver au
// même plateau : tout est entier et déterministe.
//
// Règles chinoises simplifiées, adaptées au jeu par correspondance :
// - Noir commence ; un coup pose une pierre sur une intersection libre, ou passe.
// - Les groupes adverses sans liberté sont capturés ; un coup qui laisserait son propre groupe sans liberté (suicide)
//   est interdit.
// - Superko positionnel : un coup ne peut pas recréer une position déjà vue dans la partie (cela couvre le ko simple
//   et empêche toute partie sans fin).
// - Deux passes de suite finissent la partie. Décompte par zones : pierres vivantes + intersections libres entourées
//   par une seule couleur, une fois retirées les pierres que les deux joueurs ont déclarées mortes ; komi pour Blanc.
//   Les points sont comptés en demi-points (komi 7,5 = 15) : pas de partie nulle avec un komi fractionnaire.
//
// Intersections : point = y * taille + x, (0, 0) en haut à gauche. Notation : colonnes A, B… sans I, rangées
// numérotées de bas en haut (« A1 » en bas à gauche, « J9 » en haut à droite sur 9×9), « pass » pour passer.
namespace Go {

enum class Stone : quint8 { Empty, Black, White };
Stone opponent(Stone s);

constexpr int Pass = -1;
constexpr int MinSize = 5, MaxSize = 19, DefaultSize = 9;
constexpr int DefaultKomiHalves = 15; // 7,5

QString pointToText(int size, int point);    // « C7 », « pass » ; vide si hors du plateau
int pointFromText(int size, const QString &text, bool *ok = nullptr); // Pass pour « pass »

class Game
{
public:
    enum class Error { None, Over, OutOfBoard, Occupied, Suicide, Superko };

    explicit Game(int size = DefaultSize, int komiHalves = DefaultKomiHalves);

    int size() const { return m_size; }
    int komiHalves() const { return m_komiHalves; }
    Stone at(int point) const { return m_board[point]; }
    Stone at(int x, int y) const { return m_board[y * m_size + x]; }
    Stone toPlay() const { return m_moves.size() % 2 == 0 ? Stone::Black : Stone::White; }
    const QVector<int> &moves() const { return m_moves; }
    int lastMove() const { return m_moves.isEmpty() ? Pass : m_moves.last(); } // Pass aussi au début
    int prisoners(Stone by) const { return by == Stone::Black ? m_capturedByBlack : m_capturedByWhite; }
    bool over() const { return m_passes >= 2; }

    Error check(int point) const; // le coup serait-il permis ? (sans le jouer)
    bool play(int point);         // false : refusé, rien ne change
    void resume();                // après deux passes : la partie reprend (désaccord au décompte)

    // Le groupe d'une pierre (pour marquer les pierres mortes d'un clic) ; vide sur une intersection libre
    QVector<int> chainOf(int point) const;
    QVector<int> neighbors(int point) const;

    // Décompte par zones, en demi-points. dead : pierres déclarées mortes (les autres intersections sont ignorées).
    struct Score
    {
        int black = 0, white = 0; // demi-points, komi compris pour Blanc
        Stone winner() const { return black > white ? Stone::Black : Stone::White; }
        int marginHalves() const { return black > white ? black - white : white - black; }
    };
    Score score(const QSet<int> &dead = {}) const;
    // Zone de chaque intersection au décompte : sa couleur, ou Empty si neutre
    QVector<Stone> areas(const QSet<int> &dead = {}) const;

private:
    // Joue sur board (prises comprises) ; captured : pierres prises
    Error apply(QVector<Stone> &board, int point, Stone color, int *captured) const;
    quint64 key(const QVector<Stone> &board) const; // empreinte d'une position (SHA-256 tronqué)
    int liberties(const QVector<Stone> &board, const QVector<int> &chain) const;
    QVector<int> chain(const QVector<Stone> &board, int point) const;

    int m_size;
    int m_komiHalves;
    QVector<Stone> m_board;
    QVector<int> m_moves;
    QSet<quint64> m_seen; // positions déjà vues (superko)
    int m_passes = 0;
    int m_capturedByBlack = 0, m_capturedByWhite = 0;
};

} // namespace Go
