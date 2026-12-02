#include "appevent.h"

#include <QCryptographicHash>
#include <QRandomGenerator>

#include <limits>

namespace Apps {

QString roundId(const QString &creatorOnion, const QString &nonce)
{
    QByteArray bytes("p2pchat-go-round"); // contexte né avec le go : identifiants déjà publiés
    bytes += '\0' + creatorOnion.toUtf8() + '\0' + nonce.toUtf8();
    const QByteArray digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    return nonce + QString::fromLatin1(digest.left((RoundIdLength - 8) / 2).toHex());
}

QString newRoundId(const QString &creatorOnion)
{
    return roundId(creatorOnion,
                   QStringLiteral("%1").arg(QRandomGenerator::system()->generate(), 8, 16, QLatin1Char('0')));
}

bool createdBy(const QString &round, const QString &creatorOnion)
{
    return round.size() == RoundIdLength && !creatorOnion.isEmpty() && roundId(creatorOnion, round.left(8)) == round;
}

qint64 parseNumber(QStringView text, bool *ok)
{
    *ok = false;
    const bool negative = text.startsWith(QLatin1Char('-'));
    const QStringView digits = negative ? text.mid(1) : text;
    if (digits.isEmpty() || digits.size() > 18)
        return 0;
    qint64 value = 0;
    for (const QChar c : digits) {
        if (c < QLatin1Char('0') || c > QLatin1Char('9'))
            return 0;
        value = value * 10 + (c.unicode() - '0');
    }
    *ok = true;
    return negative ? -value : value;
}

int parseInt(QStringView text, bool *ok)
{
    const qint64 value = parseNumber(text, ok);
    if (*ok && (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()))
        *ok = false;
    return *ok ? int(value) : 0;
}

} // namespace Apps
