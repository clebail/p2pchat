#include "lettro.h"

#include "haze.h" // Haze::Random : mêmes tirages sur toutes les plateformes

#include <QCryptographicHash>
#include <QtEndian>

namespace Lettro {

namespace {

const QDate Epoch(2026, 1, 1); // jour 0 de la liste

// Ordre de la liste propre à une conversation (mélange de Fisher-Yates tiré de son identifiant)
QVector<int> orderOf(const QString &groupId)
{
    const QByteArray hash = QCryptographicHash::hash(QByteArrayLiteral("p2pchat-lettro-v1") + '\0' + groupId.toUtf8(),
                                                     QCryptographicHash::Sha256);
    Haze::Random rng(qFromBigEndian<quint64>(hash.constData()));
    QVector<int> order(int(words().size()));
    for (int i = 0; i < order.size(); ++i)
        order[i] = i;
    for (int i = int(order.size()) - 1; i > 0; --i)
        std::swap(order[i], order[rng.below(i + 1)]);
    return order;
}

} // namespace

const QStringList &words()
{
    static const QStringList list = QString::fromLatin1(wordList()).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return list;
}

QString normalize(const QString &typed)
{
    QString out;
    for (const QChar c : typed.trimmed().normalized(QString::NormalizationForm_D)) {
        if (c.category() == QChar::Mark_NonSpacing)
            continue; // accent détaché par la décomposition
        const QChar u = c.toUpper();
        if (u == QChar(0x152)) // Œ
            out += QLatin1String("OE");
        else if (u == QChar(0xC6)) // Æ
            out += QLatin1String("AE");
        else
            out += u;
    }
    for (const QChar c : out)
        if (c < QLatin1Char('A') || c > QLatin1Char('Z'))
            return {};
    return out.size() == Length ? out : QString();
}

QString wordOf(const QString &groupId, const QDate &dayUtc)
{
    const QVector<int> order = orderOf(groupId);
    const qint64 n = order.size();
    const qint64 day = ((Epoch.daysTo(dayUtc) % n) + n) % n;
    return words().at(order[int(day)]);
}

QVector<Mark> mark(const QString &guess, const QString &word)
{
    QVector<Mark> marks(Length, Mark::Absent);
    if (guess.size() != Length || word.size() != Length)
        return marks;
    QHash<QChar, int> left; // lettres du mot pas encore trouvées à leur place
    for (int i = 0; i < Length; ++i) {
        if (guess[i] == word[i])
            marks[i] = Mark::Correct;
        else
            ++left[word[i]];
    }
    for (int i = 0; i < Length; ++i)
        if (marks[i] != Mark::Correct && left.value(guess[i]) > 0) {
            marks[i] = Mark::Present;
            --left[guess[i]];
        }
    return marks;
}

QString encodeResult(const QStringList &guesses, qint64 ms)
{
    return QString::number(ms) + ';' + guesses.join(',');
}

bool decodeResult(const QString &payload, QStringList *guesses, qint64 *ms)
{
    const QStringList parts = payload.split(';');
    if (parts.size() != 2)
        return false;
    bool ok = false;
    *ms = parts[0].toLongLong(&ok);
    if (!ok)
        return false;
    *guesses = parts[1].split(',');
    if (guesses->isEmpty() || guesses->size() > MaxGuesses)
        return false;
    for (const QString &g : *guesses)
        if (normalize(g) != g)
            return false; // forme normalisée seulement
    return true;
}

std::optional<Daily::Score> Rules::check(const QDate &dayUtc, const QString &payload)
{
    QStringList guesses;
    qint64 ms = 0;
    if (!decodeResult(payload, &guesses, &ms))
        return std::nullopt;
    const QString answer = word(dayUtc);
    const int found = int(guesses.indexOf(answer));
    if (found >= 0 && found != guesses.size() - 1)
        return std::nullopt; // trouvé, puis encore joué : incohérent
    if (found < 0 && guesses.size() != MaxGuesses)
        return std::nullopt; // partie pas finie
    Daily::Score score;
    score.solved = found >= 0;
    score.rank = score.solved ? int(guesses.size()) : MaxGuesses + 1;
    score.ms = ms;
    return score;
}

} // namespace Lettro
