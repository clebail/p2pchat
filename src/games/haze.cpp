#include "haze.h"

#include <QCryptographicHash>
#include <QtEndian>

#include <algorithm>

namespace Haze {

namespace {

constexpr int BackbiteMovesPerCell = 40; // mélange du chemin de départ (serpentin)
constexpr int MaxWalls = 4;

// Recherche des solutions : profondeur d'abord, numéros dans l'ordre, cases restantes d'un seul tenant
struct Solver
{
    const Puzzle &p;
    int limit, budget;
    int last = 0, found = 0, nodes = 0;
    bool aborted = false;
    QVector<bool> visited;

    Solver(const Puzzle &puzzle, int lim, int bud) : p(puzzle), limit(lim), budget(bud), visited(puzzle.cells(), false)
    {
        last = puzzle.lastNumber();
    }

    // Les cases non visitées restent-elles toutes atteignables depuis cur ?
    bool connected(int cur, int remaining)
    {
        if (remaining == 0)
            return true;
        QVector<bool> seen(p.cells(), false);
        QVector<int> stack{cur};
        seen[cur] = true;
        int reached = 0;
        while (!stack.isEmpty()) {
            const int c = stack.takeLast();
            for (int nb : p.neighbours(c))
                if (!visited[nb] && !seen[nb]) {
                    seen[nb] = true;
                    ++reached;
                    stack.append(nb);
                }
        }
        return reached == remaining;
    }

    void search(int cur, int count, int expected)
    {
        if (found >= limit || aborted)
            return;
        if (++nodes > budget) {
            aborted = true;
            return;
        }
        if (count == p.cells()) {
            if (expected > last)
                ++found;
            return;
        }
        for (int nb : p.neighbours(cur)) {
            if (visited[nb])
                continue;
            const int num = p.numbers[nb];
            if (num != 0 && num != expected)
                continue; // numéros dans l'ordre
            if (num == last && count + 1 != p.cells())
                continue; // le dernier numéro termine le chemin
            visited[nb] = true;
            if (connected(nb, p.cells() - count - 1))
                search(nb, count + 1, num != 0 ? expected + 1 : expected);
            visited[nb] = false;
            if (found >= limit || aborted)
                return;
        }
    }
};

// Chemin passant par toutes les cases : serpentin, puis mélangé par « backbite » (une extrémité se raccroche à une
// voisine du chemin, et le morceau détaché est retourné)
QVector<int> randomPath(int size, Random &rng)
{
    const int n = size * size;
    QVector<int> path;
    for (int r = 0; r < size; ++r)
        for (int c = 0; c < size; ++c)
            path.append(r * size + (r % 2 == 0 ? c : size - 1 - c));
    QVector<int> index(n);
    auto reindex = [&] {
        for (int i = 0; i < n; ++i)
            index[path[i]] = i;
    };
    reindex();
    for (int move = 0; move < BackbiteMovesPerCell * n; ++move) {
        if (rng.below(2) == 1)
            std::reverse(path.begin(), path.end()); // l'autre extrémité
        reindex();
        const int head = path[0];
        const int r = head / size, c = head % size;
        QVector<int> around;
        if (r > 0)
            around.append(head - size);
        if (c > 0)
            around.append(head - 1);
        if (c < size - 1)
            around.append(head + 1);
        if (r < size - 1)
            around.append(head + size);
        const int to = around[rng.below(int(around.size()))];
        const int i = index[to];
        if (i <= 1)
            continue; // déjà relié à la tête
        std::reverse(path.begin(), path.begin() + i); // path[i-1] devient la tête, path[0] touche path[i]
    }
    return path;
}

void placeNumbers(Puzzle &p, const QVector<bool> &marked)
{
    p.numbers.fill(0);
    int k = 0;
    for (int i = 0; i < p.solution.size(); ++i)
        if (marked[i])
            p.numbers[p.solution[i]] = ++k;
}

bool unique(const Puzzle &p)
{
    return countSolutions(p, 2) == 1;
}

} // namespace

quint64 Random::next()
{
    quint64 z = (m_state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

int Random::below(int n)
{
    const quint64 un = quint64(n);
    const quint64 threshold = (0 - un) % un; // les premiers tirages fausseraient le modulo
    for (;;) {
        const quint64 r = next();
        if (r >= threshold)
            return int(r % un);
    }
}

int Puzzle::lastNumber() const
{
    int last = 0;
    for (int n : numbers)
        last = qMax(last, n);
    return last;
}

bool Puzzle::isOpen(int a, int b) const
{
    if (a > b)
        std::swap(a, b);
    if (a < 0 || b >= cells())
        return false;
    if (b == a + 1 && a / size == b / size)
        return !wallRight[a];
    if (b == a + size)
        return !wallDown[a];
    return false;
}

QVector<int> Puzzle::neighbours(int cell) const
{
    QVector<int> out;
    for (int nb : {cell - size, cell - 1, cell + 1, cell + size})
        if (isOpen(cell, nb))
            out.append(nb);
    return out;
}

QString Puzzle::toString() const
{
    QString s;
    for (int r = 0; r < size; ++r) {
        for (int c = 0; c < size; ++c) {
            const int cell = r * size + c;
            s += numbers[cell] ? QString::number(numbers[cell]).rightJustified(2) : QStringLiteral(" .");
            if (c < size - 1)
                s += wallRight[cell] ? '|' : ' ';
        }
        s += '\n';
        if (r < size - 1) {
            for (int c = 0; c < size; ++c)
                s += wallDown[r * size + c] ? QStringLiteral("__ ") : QStringLiteral("   ");
            s += '\n';
        }
    }
    return s;
}

quint64 seedFor(const QString &groupId, const QDate &dayUtc)
{
    const QByteArray material = QByteArrayLiteral("p2pchat-haze-v1") + '\0' + groupId.toUtf8() + '\0'
                                + dayUtc.toString(Qt::ISODate).toLatin1();
    const QByteArray hash = QCryptographicHash::hash(material, QCryptographicHash::Sha256);
    return qFromBigEndian<quint64>(hash.constData());
}

Puzzle generate(quint64 seed, int size)
{
    Random rng(seed);
    Puzzle p;
    p.size = size;
    const int n = size * size;
    p.numbers = QVector<int>(n, 0);
    p.wallRight = QVector<bool>(n, false);
    p.wallDown = QVector<bool>(n, false);
    p.solution = randomPath(size, rng);

    // Murs : entre deux voisines que le chemin ne relie pas (la solution tirée reste valable)
    QVector<int> index(n);
    for (int i = 0; i < n; ++i)
        index[p.solution[i]] = i;
    QVector<QPair<int, int>> candidates; // (case, 0 : droite / 1 : dessous)
    for (int cell = 0; cell < n; ++cell) {
        if (cell % size < size - 1 && qAbs(index[cell] - index[cell + 1]) != 1)
            candidates.append({cell, 0});
        if (cell + size < n && qAbs(index[cell] - index[cell + size]) != 1)
            candidates.append({cell, 1});
    }
    const int walls = qMin(rng.below(MaxWalls + 1), int(candidates.size()));
    for (int w = 0; w < walls; ++w) {
        const int pick = w + rng.below(int(candidates.size()) - w); // tirage sans remise (Fisher-Yates partiel)
        std::swap(candidates[w], candidates[pick]);
        (candidates[w].second == 0 ? p.wallRight : p.wallDown)[candidates[w].first] = true;
    }

    // Numéros : le départ et l'arrivée, puis d'autres au hasard le long du chemin jusqu'à une solution unique...
    QVector<bool> marked(n, false);
    marked[0] = marked[n - 1] = true;
    placeNumbers(p, marked);
    while (!unique(p)) {
        QVector<int> free;
        for (int i = 1; i < n - 1; ++i)
            if (!marked[i])
                free.append(i);
        if (free.isEmpty())
            break; // tout est numéroté : unique par construction
        marked[free[rng.below(int(free.size()))]] = true;
        placeNumbers(p, marked);
    }
    // ... puis on retire ceux qui ne servent à rien (dans un ordre tiré au hasard)
    QVector<int> used;
    for (int i = 1; i < n - 1; ++i)
        if (marked[i])
            used.append(i);
    for (int i = int(used.size()) - 1; i > 0; --i)
        std::swap(used[i], used[rng.below(i + 1)]);
    for (int i : used) {
        marked[i] = false;
        placeNumbers(p, marked);
        if (!unique(p)) {
            marked[i] = true;
            placeNumbers(p, marked);
        }
    }
    return p;
}

bool isSolution(const Puzzle &puzzle, const QVector<int> &path)
{
    const int n = puzzle.cells();
    if (n == 0 || path.size() != n)
        return false;
    QVector<bool> seen(n, false);
    int expected = 1;
    for (int i = 0; i < n; ++i) {
        const int cell = path[i];
        if (cell < 0 || cell >= n || seen[cell])
            return false;
        seen[cell] = true;
        if (i > 0 && !puzzle.isOpen(path[i - 1], cell))
            return false;
        if (const int num = puzzle.numbers[cell]) {
            if (num != expected)
                return false;
            ++expected;
        } else if (i == 0) {
            return false; // départ hors du 1
        }
    }
    return expected == puzzle.lastNumber() + 1 && puzzle.numbers[path.last()] == puzzle.lastNumber();
}

int countSolutions(const Puzzle &puzzle, int limit, int budget)
{
    const int start = int(puzzle.numbers.indexOf(1));
    if (start < 0 || puzzle.lastNumber() < 2)
        return 0;
    Solver s(puzzle, limit, budget);
    s.visited[start] = true;
    if (s.connected(start, puzzle.cells() - 1))
        s.search(start, 1, 2);
    return s.aborted ? -1 : s.found;
}

} // namespace Haze
