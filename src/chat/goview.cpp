#include "goview.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QRadialGradient>

#include <algorithm>

namespace {

const QColor Wood("#dcb35c"), Line("#3d2b12"), Label("#5c4521"), LastMove("#d93025");

// Points de repère (hoshi) : 3-3 et centre en 9×9, 4-4 au-delà
QVector<int> starPoints(int size)
{
    if (size < 9)
        return {};
    const int e = size >= 13 ? 3 : 2, m = size / 2, f = size - 1 - e;
    QVector<int> xs{e, f};
    if (size >= 19)
        xs.insert(1, m);
    QVector<int> out;
    for (int y : xs)
        for (int x : xs)
            out << y * size + x;
    out << m * size + m;
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace

GoView::GoView(QWidget *parent) : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    QSizePolicy sp(QSizePolicy::Expanding, QSizePolicy::Expanding);
    sp.setHeightForWidth(true);
    setSizePolicy(sp);
}

void GoView::setGame(const Go::Game &game)
{
    m_game = game;
    if (m_hover >= game.size() * game.size())
        m_hover = -1;
    update();
}

void GoView::setInteractive(bool interactive)
{
    m_interactive = interactive;
    setCursor(interactive ? Qt::PointingHandCursor : Qt::ArrowCursor);
    update();
}

void GoView::setCounting(bool counting)
{
    m_counting = counting;
    update();
}

void GoView::setMarking(bool marking)
{
    m_marking = marking;
    if (marking)
        setCursor(Qt::PointingHandCursor);
    else if (!m_interactive)
        setCursor(Qt::ArrowCursor);
    update();
}

void GoView::setDead(const QSet<int> &dead)
{
    m_dead = dead;
    update();
}

void GoView::toggleDead(int point)
{
    const QVector<int> chain = m_game.chainOf(point);
    if (chain.isEmpty())
        return;
    const bool dead = !m_dead.contains(point);
    for (int p : chain) {
        if (dead)
            m_dead.insert(p);
        else
            m_dead.remove(p);
    }
    update();
    emit deadChanged();
}

qreal GoView::step() const
{
    // Une marge d'un écart et demi de chaque côté : les coordonnées et les pierres du bord
    return qMin(width(), height()) / (m_game.size() + 2.0);
}

QPointF GoView::origin() const
{
    const qreal s = step(), side = s * (m_game.size() - 1);
    return {(width() - side) / 2, (height() - side) / 2};
}

QPointF GoView::pointCenter(int point) const
{
    const int n = m_game.size();
    return origin() + QPointF(point % n, point / n) * step();
}

int GoView::pointAt(const QPointF &pos) const
{
    const qreal s = step();
    const QPointF rel = (pos - origin()) / s;
    const int x = qRound(rel.x()), y = qRound(rel.y()), n = m_game.size();
    if (x < 0 || y < 0 || x >= n || y >= n)
        return -1;
    if (QLineF(pos, origin() + QPointF(x, y) * s).length() > s * 0.48)
        return -1;
    return y * n + x;
}

bool GoView::playable(int point) const
{
    return m_interactive && point >= 0 && m_game.check(point) == Go::Game::Error::None;
}

void GoView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const int n = m_game.size();
    const qreal s = step();
    const QPointF o = origin();
    const qreal side = s * (n - 1);

    p.setPen(Qt::NoPen);
    p.setBrush(Wood);
    p.drawRoundedRect(QRectF(o - QPointF(s, s), QSizeF(side + 2 * s, side + 2 * s)), 6, 6);

    // Lignes, hoshi, coordonnées (A, B… sans I ; rangées de bas en haut)
    p.setPen(QPen(Line, qMax(1.0, s / 28)));
    for (int i = 0; i < n; ++i) {
        p.drawLine(o + QPointF(0, i * s), o + QPointF(side, i * s));
        p.drawLine(o + QPointF(i * s, 0), o + QPointF(i * s, side));
    }
    p.setBrush(Line);
    for (int star : starPoints(n))
        p.drawEllipse(pointCenter(star), s / 9, s / 9);
    QFont f = font();
    f.setPixelSize(qMax(8, int(s * 0.32)));
    p.setFont(f);
    p.setPen(Label);
    for (int i = 0; i < n; ++i) {
        const QString column = Go::pointToText(n, i).left(1), row = QString::number(n - i);
        const QSizeF box(s, s * 0.6);
        for (qreal y : {o.y() - s * 0.82, o.y() + side + s * 0.5})
            p.drawText(QRectF(QPointF(o.x() + i * s - s / 2, y - box.height() / 2 + s * 0.15), box), Qt::AlignCenter,
                       column);
        for (qreal x : {o.x() - s * 0.72, o.x() + side + s * 0.72})
            p.drawText(QRectF(QPointF(x - s / 2, o.y() + i * s - box.height() / 2), box), Qt::AlignCenter, row);
    }

    // Pierres : un léger relief
    const qreal r = s * 0.47;
    auto stone = [&](int point, Go::Stone color, qreal opacity) {
        const QPointF c = pointCenter(point);
        QRadialGradient g(c - QPointF(r / 3, r / 3), r * 1.3);
        if (color == Go::Stone::Black) {
            g.setColorAt(0, QColor("#5a5a5a"));
            g.setColorAt(1, QColor("#0a0a0a"));
        } else {
            g.setColorAt(0, QColor("#ffffff"));
            g.setColorAt(1, QColor("#c8c8c8"));
        }
        p.setOpacity(opacity);
        p.setPen(QPen(QColor(0, 0, 0, 90), 0.8));
        p.setBrush(g);
        p.drawEllipse(c, r, r);
        p.setOpacity(1);
    };
    for (int pt = 0; pt < n * n; ++pt)
        if (m_game.at(pt) != Go::Stone::Empty)
            stone(pt, m_game.at(pt), m_counting && m_dead.contains(pt) ? 0.35 : 1);
    if (m_counting) {
        const QVector<Go::Stone> areas = m_game.areas(m_dead);
        for (int pt = 0; pt < n * n; ++pt) {
            const QPointF c = pointCenter(pt);
            if (m_dead.contains(pt)) { // barrée
                p.setPen(QPen(LastMove, qMax(1.5, s / 16)));
                p.drawLine(c + QPointF(-r / 2, -r / 2), c + QPointF(r / 2, r / 2));
                p.drawLine(c + QPointF(-r / 2, r / 2), c + QPointF(r / 2, -r / 2));
            }
            if (areas[pt] != Go::Stone::Empty && (m_game.at(pt) == Go::Stone::Empty || m_dead.contains(pt))) {
                p.setPen(QPen(QColor(0, 0, 0, 120), 0.8));
                p.setBrush(areas[pt] == Go::Stone::Black ? QColor("#111111") : QColor("#fafafa"));
                p.drawRect(QRectF(c - QPointF(s * 0.14, s * 0.14), QSizeF(s * 0.28, s * 0.28)));
            }
        }
    }
    const int last = m_game.lastMove();
    if (!m_counting && last >= 0 && m_game.at(last) != Go::Stone::Empty) {
        p.setPen(QPen(m_game.at(last) == Go::Stone::Black ? QColor(Qt::white) : LastMove, qMax(1.5, s / 14)));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(pointCenter(last), r * 0.45, r * 0.45);
    }
    if (playable(m_hover)) {
        stone(m_hover, m_game.toPlay(), 0.5);
    } else if ((m_interactive || m_marking) && hasFocus() && m_hover >= 0) { // curseur clavier
        p.setPen(QPen(LastMove, 1.5, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(pointCenter(m_hover) - QPointF(r, r), QSizeF(2 * r, 2 * r)));
    }
}

void GoView::mouseMoveEvent(QMouseEvent *e)
{
    const int pt = pointAt(e->pos());
    if (pt != m_hover) {
        m_hover = pt;
        update();
    }
}

void GoView::leaveEvent(QEvent *)
{
    if (hasFocus())
        return; // curseur clavier : il reste
    m_hover = -1;
    update();
}

void GoView::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton)
        return;
    const int pt = pointAt(e->pos());
    if (m_marking && pt >= 0)
        toggleDead(pt);
    else if (playable(pt))
        emit pointClicked(pt);
}

void GoView::keyPressEvent(QKeyEvent *e)
{
    const int n = m_game.size();
    if (!m_interactive && !m_marking) {
        QWidget::keyPressEvent(e);
        return;
    }
    if (m_hover < 0)
        m_hover = (n / 2) * n + n / 2;
    int x = m_hover % n, y = m_hover / n;
    switch (e->key()) {
    case Qt::Key_Left: x = qMax(0, x - 1); break;
    case Qt::Key_Right: x = qMin(n - 1, x + 1); break;
    case Qt::Key_Up: y = qMax(0, y - 1); break;
    case Qt::Key_Down: y = qMin(n - 1, y + 1); break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        if (m_marking)
            toggleDead(m_hover);
        else if (playable(m_hover))
            emit pointClicked(m_hover);
        return;
    default:
        QWidget::keyPressEvent(e);
        return;
    }
    m_hover = y * n + x;
    update();
}
