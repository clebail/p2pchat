#include "appevent.h"

#include <QCryptographicHash>
#include <QRandomGenerator>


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

} // namespace Apps
