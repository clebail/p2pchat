#include "lettroview.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

namespace {

// Couleurs Material 3, comme la conversation et Haze
const QColor CorrectColor("#146c2e"), PresentColor("#c28a00"), AbsentColor("#5f6368");
const QColor EmptyBorder("#dde3ea"), TypedBorder("#5f6368"), KeyColor("#e9eef6"), Ink("#1f1f1f");

QColor colorOf(Lettro::Mark m)
{
    return m == Lettro::Mark::Correct ? CorrectColor : m == Lettro::Mark::Present ? PresentColor : AbsentColor;
}

constexpr qreal KeyboardShare = 0.36; // part de la hauteur pour le clavier

} // namespace

LettroView::LettroView(QWidget *parent) : QWidget(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void LettroView::setWord(const QString &word)
{
    m_word = word;
    m_guesses.clear();
    m_current.clear();
    update();
}

void LettroView::setGuesses(const QStringList &guesses)
{
    m_guesses = guesses.mid(0, Lettro::MaxGuesses);
    m_current.clear();
    update();
}

bool LettroView::finishedGame() const
{
    return m_guesses.contains(m_word) || m_guesses.size() >= Lettro::MaxGuesses;
}

void LettroView::type(QChar letter)
{
    if (m_readOnly || finishedGame() || m_current.size() >= Lettro::Length)
        return;
    const QString decomposed = QString(letter).normalized(QString::NormalizationForm_D); // « é » -> « e » + accent
    const QChar u = decomposed.isEmpty() ? QChar() : decomposed.at(0).toUpper();
    if (u < QLatin1Char('A') || u > QLatin1Char('Z'))
        return;
    m_current += u;
    update();
}

void LettroView::erase()
{
    if (m_readOnly || m_current.isEmpty())
        return;
    m_current.chop(1);
    update();
}

void LettroView::submit()
{
    if (m_readOnly || finishedGame())
        return;
    if (m_current.size() != Lettro::Length) {
        emit rejected(tr("Il faut 5 lettres."));
        return;
    }
    if (!Lettro::words().contains(m_current) && m_validator && !m_validator(m_current)) {
        emit rejected(tr("« %1 » n'est pas dans le dictionnaire.").arg(m_current));
        return;
    }
    m_guesses << m_current;
    m_current.clear();
    update();
    emit accepted();
    if (finishedGame())
        emit finished(m_guesses.last() == m_word);
}

qreal LettroView::gridHeight() const
{
    return height() * (1.0 - KeyboardShare);
}

QList<LettroView::Key> LettroView::keys() const
{
    static const QStringList rows{QStringLiteral("AZERTYUIOP"), QStringLiteral("QSDFGHJKLM"),
                                  QStringLiteral("WXCVBN")};
    QList<Key> out;
    const qreal top = gridHeight() + 8, rowH = (height() - top - 4) / 3, gap = 4;
    const qreal keyW = (width() - 8 - gap * 9) / 10.0;
    for (int r = 0; r < 3; ++r) {
        const QString &row = rows[r];
        const qreal y = top + r * rowH;
        // Dernière rangée : Entrée et Effacer de part et d'autre, une fois et demie plus larges
        const qreal wide = keyW * 1.5;
        qreal x = r < 2 ? (width() - (row.size() * keyW + (row.size() - 1) * gap)) / 2
                        : (width() - (row.size() * keyW + 2 * wide + (row.size() + 1) * gap)) / 2;
        if (r == 2) {
            out.append({tr("Entrée"), QRectF(x, y, wide, rowH - gap), Qt::Key_Return});
            x += wide + gap;
        }
        for (const QChar c : row) {
            out.append({QString(c), QRectF(x, y, keyW, rowH - gap), c.unicode()});
            x += keyW + gap;
        }
        if (r == 2)
            out.append({QStringLiteral("⌫"), QRectF(x, y, wide, rowH - gap), Qt::Key_Backspace});
    }
    return out;
}

void LettroView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    // Grille : 6 rangées de 5 cases carrées, centrée
    const qreal gap = 6;
    const qreal side = qMin((width() - 4 * gap - 8) / Lettro::Length, (gridHeight() - 5 * gap - 8) / Lettro::MaxGuesses);
    const qreal left = (width() - (Lettro::Length * side + 4 * gap)) / 2, top = 4;
    QFont f = font();
    f.setBold(true);
    f.setPixelSize(qMax(10, int(side * 0.5)));
    p.setFont(f);
    QHash<QChar, Lettro::Mark> best; // pour le clavier : la meilleure marque de chaque lettre
    for (int r = 0; r < Lettro::MaxGuesses; ++r) {
        const bool played = r < m_guesses.size();
        const QString text = played ? m_guesses[r] : r == m_guesses.size() ? m_current : QString();
        const QVector<Lettro::Mark> marks = played ? Lettro::mark(m_guesses[r], m_word) : QVector<Lettro::Mark>();
        for (int c = 0; c < Lettro::Length; ++c) {
            const QRectF cell(left + c * (side + gap), top + r * (side + gap), side, side);
            const QChar letter = c < text.size() ? text.at(c) : QChar();
            if (played) {
                p.setPen(Qt::NoPen);
                p.setBrush(colorOf(marks[c]));
                p.drawRoundedRect(cell, 4, 4);
                p.setPen(Qt::white);
                const auto it = best.find(letter);
                if (it == best.end() || int(marks[c]) > int(*it))
                    best.insert(letter, marks[c]);
            } else {
                p.setPen(QPen(letter.isNull() ? EmptyBorder : TypedBorder, 2));
                p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(cell.adjusted(1, 1, -1, -1), 4, 4);
                p.setPen(Ink);
            }
            if (!letter.isNull())
                p.drawText(cell, Qt::AlignCenter, QString(letter));
        }
    }

    // Clavier
    QFont kf = font();
    kf.setBold(true);
    p.setFont(kf);
    for (const Key &k : keys()) {
        const auto it = best.constFind(QChar(k.code));
        const bool known = k.label.size() == 1 && it != best.cend();
        p.setPen(Qt::NoPen);
        p.setBrush(known ? colorOf(*it) : KeyColor);
        p.drawRoundedRect(k.rect, 5, 5);
        p.setPen(known ? Qt::white : Ink);
        p.drawText(k.rect, Qt::AlignCenter, k.label);
    }

    if (hasFocus() && !m_readOnly && !finishedGame()) {
        p.setPen(QPen(TypedBorder, 1, Qt::DotLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(rect().adjusted(0, 0, -1, -1));
    }
}

void LettroView::mousePressEvent(QMouseEvent *e)
{
    if (e->button() != Qt::LeftButton)
        return;
    for (const Key &k : keys())
        if (k.rect.contains(e->pos())) {
            if (k.code == Qt::Key_Return)
                submit();
            else if (k.code == Qt::Key_Backspace)
                erase();
            else
                type(QChar(k.code));
            return;
        }
}

void LettroView::keyPressEvent(QKeyEvent *e)
{
    switch (e->key()) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        submit();
        return;
    case Qt::Key_Backspace:
        erase();
        return;
    default:
        break;
    }
    if (e->text().size() == 1 && e->text()[0].isLetter()) {
        type(e->text()[0]);
        return;
    }
    QWidget::keyPressEvent(e);
}
