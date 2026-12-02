#include "go.h"

#include <QCryptographicHash>

namespace Go {

namespace {

const QString Columns = QStringLiteral("ABCDEFGHJKLMNOPQRST"); // sans I, comme sur un goban

} // namespace

Stone opponent(Stone s)
{
    return s == Stone::Black ? Stone::White : s == Stone::White ? Stone::Black : Stone::Empty;
}

QString pointToText(int size, int point)
{
    if (point == Pass)
        return QStringLiteral("pass");
    if (size < MinSize || size > MaxSize || point < 0 || point >= size * size)
        return {};
    return Columns.at(point % size) + QString::number(size - point / size);
}

int pointFromText(int size, const QString &text, bool *ok)
{
    if (ok)
        *ok = false;
    const QString t = text.trimmed().toUpper();
    if (t == QLatin1String("PASS")) {
        if (ok)
            *ok = true;
        return Pass;
    }
    if (size < MinSize || size > MaxSize || t.size() < 2 || t.size() > 3)
        return Pass;
    const int x = int(Columns.indexOf(t.at(0)));
    bool numeric = false;
    const int row = t.mid(1).toInt(&numeric);
    if (x < 0 || x >= size || !numeric || row < 1 || row > size || t.at(1) == QLatin1Char('0'))
        return Pass;
    if (ok)
        *ok = true;
    return (size - row) * size + x;
}

Game::Game(int size, int komiHalves)
    : m_size(qBound(MinSize, size, MaxSize)), m_komiHalves(komiHalves),
      m_board(m_size * m_size, Stone::Empty)
{
    m_seen.insert(key(m_board));
}

QVector<int> Game::neighbors(int point) const
{
    QVector<int> out;
    const int x = point % m_size, y = point / m_size;
    if (x > 0)
        out << point - 1;
    if (x < m_size - 1)
        out << point + 1;
    if (y > 0)
        out << point - m_size;
    if (y < m_size - 1)
        out << point + m_size;
    return out;
}

QVector<int> Game::chain(const QVector<Stone> &board, int point) const
{
    const Stone color = board[point];
    if (color == Stone::Empty)
        return {};
    QVector<int> out{point};
    QVector<bool> seen(board.size(), false);
    seen[point] = true;
    for (int i = 0; i < out.size(); ++i)
        for (int n : neighbors(out[i]))
            if (!seen[n] && board[n] == color) {
                seen[n] = true;
                out << n;
            }
    return out;
}

int Game::liberties(const QVector<Stone> &board, const QVector<int> &chain) const
{
    QSet<int> libs;
    for (int p : chain)
        for (int n : neighbors(p))
            if (board[n] == Stone::Empty)
                libs.insert(n);
    return int(libs.size());
}

quint64 Game::key(const QVector<Stone> &board) const
{
    // Une empreinte plutôt que la position entière : une partie se copie à chaque embranchement (cf. gomatch.cpp)
    QByteArray bytes(board.size(), '\0');
    for (int i = 0; i < board.size(); ++i)
        bytes[i] = char(board[i]);
    const QByteArray digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    quint64 out = 0;
    for (int i = 0; i < 8; ++i)
        out = (out << 8) | quint8(digest[i]);
    return out;
}

Game::Error Game::apply(QVector<Stone> &board, int point, Stone color, int *captured) const
{
    if (point < 0 || point >= board.size())
        return Error::OutOfBoard;
    if (board[point] != Stone::Empty)
        return Error::Occupied;
    board[point] = color;
    *captured = 0;
    for (int n : neighbors(point)) {
        if (board[n] != opponent(color))
            continue;
        const QVector<int> group = chain(board, n);
        if (liberties(board, group) == 0) {
            for (int p : group)
                board[p] = Stone::Empty;
            *captured += int(group.size());
        }
    }
    if (liberties(board, chain(board, point)) == 0)
        return Error::Suicide;
    return Error::None;
}

Game::Error Game::check(int point) const
{
    if (over())
        return Error::Over;
    if (point == Pass)
        return Error::None;
    QVector<Stone> board = m_board;
    int captured = 0;
    const Error e = apply(board, point, toPlay(), &captured);
    if (e != Error::None)
        return e;
    return m_seen.contains(key(board)) ? Error::Superko : Error::None;
}

bool Game::play(int point)
{
    if (check(point) != Error::None)
        return false;
    const Stone color = toPlay();
    m_moves << point;
    if (point == Pass) {
        ++m_passes;
        return true;
    }
    int captured = 0;
    apply(m_board, point, color, &captured);
    (color == Stone::Black ? m_capturedByBlack : m_capturedByWhite) += captured;
    m_seen.insert(key(m_board));
    m_passes = 0;
    return true;
}

void Game::resume()
{
    m_passes = 0;
}

QVector<int> Game::chainOf(int point) const
{
    if (point < 0 || point >= m_board.size())
        return {};
    return chain(m_board, point);
}

QVector<Stone> Game::areas(const QSet<int> &dead) const
{
    // Pierres mortes retirées ; puis chaque zone libre va à la couleur qui l'entoure seule
    QVector<Stone> board = m_board;
    for (int p : dead)
        if (p >= 0 && p < board.size())
            board[p] = Stone::Empty;
    QVector<Stone> out = board;
    QVector<bool> seen(board.size(), false);
    for (int start = 0; start < board.size(); ++start) {
        if (board[start] != Stone::Empty || seen[start])
            continue;
        QVector<int> region{start};
        seen[start] = true;
        bool black = false, white = false;
        for (int i = 0; i < region.size(); ++i)
            for (int n : neighbors(region[i])) {
                if (board[n] == Stone::Empty) {
                    if (!seen[n]) {
                        seen[n] = true;
                        region << n;
                    }
                } else {
                    (board[n] == Stone::Black ? black : white) = true;
                }
            }
        const Stone owner = black == white ? Stone::Empty : black ? Stone::Black : Stone::White;
        for (int p : region)
            out[p] = owner;
    }
    return out;
}

Game::Score Game::score(const QSet<int> &dead) const
{
    Score s;
    s.white = m_komiHalves;
    for (Stone a : areas(dead)) {
        if (a == Stone::Black)
            s.black += 2;
        else if (a == Stone::White)
            s.white += 2;
    }
    return s;
}

} // namespace Go
