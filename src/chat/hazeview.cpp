#include "hazeview.h"

#include "chatstyle.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

namespace {

// Couleurs Material 3, comme la conversation (cf. chatstyle.h)
const QColor CellColor("#f8fafd"), GridColor("#dde3ea"), WallColor("#1f1f1f");
const QColor PathCell = ChatStyle::MineBubble, PathLine("#0b57d0"), SolvedLine("#146c2e"), SolvedCell("#c4eed0");
const QColor NumberDisc("#1f1f1f"), NumberText("#ffffff");

} // namespace

HazeView::HazeView(QWidget *parent) : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(false);
    setCursor(Qt::PointingHandCursor);
    QSizePolicy sp(QSizePolicy::Expanding, QSizePolicy::Expanding);
    sp.setHeightForWidth(true);
    setSizePolicy(sp);
}

void HazeView::setPuzzle(const Haze::Puzzle &puzzle)
{
    m_puzzle = puzzle;
    m_path.clear();
    m_solved = false;
    update();
}

void HazeView::setPath(const QVector<int> &path)
{
    m_path = path;
    m_solved = Haze::isSolution(m_puzzle, m_path);
    update();
}

void HazeView::setReadOnly(bool readOnly)
{
    m_readOnly = readOnly;
    setCursor(readOnly ? Qt::ArrowCursor : Qt::PointingHandCursor);
}

void HazeView::clearPath()
{
    if (m_readOnly || m_path.isEmpty())
        return;
    m_path.clear();
    changed();
}

QSize HazeView::sizeHint() const
{
    return {360, 360};
}

QSize HazeView::minimumSizeHint() const
{
    return {240, 240};
}

QRectF HazeView::board() const
{
    const qreal side = qMin(width(), height()) - 2.0;
    return {(width() - side) / 2, (height() - side) / 2, side, side};
}

QRectF HazeView::cellRect(int cell) const
{
    const QRectF b = board();
    const qreal s = b.width() / qMax(1, m_puzzle.size);
    return {b.left() + (cell % m_puzzle.size) * s, b.top() + (cell / m_puzzle.size) * s, s, s};
}

int HazeView::cellAt(const QPointF &pos) const
{
    const QRectF b = board();
    if (m_puzzle.size == 0 || !b.contains(pos))
        return -1;
    const qreal s = b.width() / m_puzzle.size;
    const int c = qBound(0, int((pos.x() - b.left()) / s), m_puzzle.size - 1);
    const int r = qBound(0, int((pos.y() - b.top()) / s), m_puzzle.size - 1);
    return r * m_puzzle.size + c;
}

void HazeView::enter(int cell)
{
    if (m_readOnly || m_solved || cell < 0)
        return;
    if (m_path.isEmpty()) {
        if (m_puzzle.numbers.value(cell) == 1) { // on part du 1
            m_path << cell;
            changed();
        }
        return;
    }
    if (cell == m_path.last())
        return;
    if (m_path.size() >= 2 && cell == m_path[m_path.size() - 2]) { // retour en arrière
        m_path.removeLast();
        changed();
        return;
    }
    if (!m_path.contains(cell) && m_puzzle.isOpen(m_path.last(), cell)) {
        m_path << cell;
        changed();
    }
}

void HazeView::changed()
{
    update();
    emit pathChanged();
    if (!m_solved && Haze::isSolution(m_puzzle, m_path)) {
        m_solved = true;
        emit solved();
    }
}

void HazeView::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton || m_readOnly || m_solved)
        return;
    const int cell = cellAt(e->pos());
    const int at = int(m_path.indexOf(cell));
    if (at >= 0 && at < m_path.size() - 1) { // clic sur le chemin : raccourci jusqu'à cette case
        m_path.resize(at + 1);
        changed();
        return;
    }
    if (cell >= 0 && m_puzzle.numbers.value(cell) == 1 && !m_path.isEmpty() && at < 0) {
        m_path.clear(); // le 1 recliqué : on repart de zéro
    }
    enter(cell);
}

void HazeView::mouseMoveEvent(QMouseEvent *e)
{
    if (!(e->buttons() & Qt::LeftButton))
        return;
    enter(cellAt(e->pos()));
}

void HazeView::keyPressEvent(QKeyEvent *e)
{
    if (m_readOnly || m_solved || m_puzzle.size == 0) {
        QWidget::keyPressEvent(e);
        return;
    }
    if (e->key() == Qt::Key_Backspace) {
        if (!m_path.isEmpty()) {
            m_path.removeLast();
            changed();
        }
        return;
    }
    int step = 0;
    switch (e->key()) {
    case Qt::Key_Up: step = -m_puzzle.size; break;
    case Qt::Key_Down: step = m_puzzle.size; break;
    case Qt::Key_Left: step = -1; break;
    case Qt::Key_Right: step = 1; break;
    default: QWidget::keyPressEvent(e); return;
    }
    if (m_path.isEmpty()) {
        enter(int(m_puzzle.numbers.indexOf(1)));
        return;
    }
    const int to = m_path.last() + step;
    if (m_puzzle.isOpen(m_path.last(), to))
        enter(to);
}

void HazeView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (m_puzzle.size == 0)
        return;
    const QRectF b = board();
    const qreal s = b.width() / m_puzzle.size;

    // Cases, puis celles du chemin
    p.setPen(Qt::NoPen);
    p.setBrush(CellColor);
    p.drawRoundedRect(b, 6, 6);
    p.setBrush(m_solved ? SolvedCell : PathCell);
    for (int cell : m_path)
        p.drawRect(cellRect(cell).adjusted(0.5, 0.5, -0.5, -0.5));

    // Quadrillage
    p.setPen(QPen(GridColor, 1));
    for (int i = 1; i < m_puzzle.size; ++i) {
        p.drawLine(QPointF(b.left() + i * s, b.top()), QPointF(b.left() + i * s, b.bottom()));
        p.drawLine(QPointF(b.left(), b.top() + i * s), QPointF(b.right(), b.top() + i * s));
    }

    // Chemin : un trait épais d'un centre de case à l'autre
    if (m_path.size() >= 2) {
        QPainterPath line;
        line.moveTo(cellRect(m_path.first()).center());
        for (int i = 1; i < m_path.size(); ++i)
            line.lineTo(cellRect(m_path[i]).center());
        p.setPen(QPen(m_solved ? SolvedLine : PathLine, s * 0.28, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(line);
    }

    // Murs, et le tour de la grille
    p.setPen(QPen(WallColor, qMax(3.0, s * 0.09), Qt::SolidLine, Qt::RoundCap));
    for (int cell = 0; cell < m_puzzle.cells(); ++cell) {
        const QRectF r = cellRect(cell);
        if (m_puzzle.wallRight.value(cell) && cell % m_puzzle.size < m_puzzle.size - 1)
            p.drawLine(r.topRight(), r.bottomRight());
        if (m_puzzle.wallDown.value(cell) && cell + m_puzzle.size < m_puzzle.cells())
            p.drawLine(r.bottomLeft(), r.bottomRight());
    }
    p.setPen(QPen(WallColor, 2));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(b.adjusted(1, 1, -1, -1), 6, 6);

    // Numéros
    QFont f = font();
    f.setBold(true);
    f.setPixelSize(qMax(10, int(s * 0.32)));
    p.setFont(f);
    for (int cell = 0; cell < m_puzzle.cells(); ++cell) {
        const int n = m_puzzle.numbers.value(cell);
        if (!n)
            continue;
        const QRectF r = cellRect(cell);
        const qreal d = s * 0.56;
        const QRectF disc(r.center().x() - d / 2, r.center().y() - d / 2, d, d);
        p.setPen(Qt::NoPen);
        p.setBrush(NumberDisc);
        p.drawEllipse(disc);
        p.setPen(NumberText);
        p.drawText(disc, Qt::AlignCenter, QString::number(n));
    }

    if (hasFocus() && !m_readOnly && !m_solved) {
        p.setPen(QPen(PathLine, 2, Qt::DotLine));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(b.adjusted(3, 3, -3, -3), 5, 5);
    }
}
