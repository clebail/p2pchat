#include "invitation.h"

#include "protocol.h"

#include <QJsonObject>

static const QString Prefix = QStringLiteral("P2PCHAT-");

QString Invitation::toCode() const
{
    QJsonObject o{{"v", 3},
                        {"k", Protocol::toB64(secret)},
                        {"o", onion},
                        {"n", nickname},
                        {"i", Protocol::toB64(identityKey)}};
    if (!groupId.isEmpty())
        o.insert("g", groupId); // ignoré par les versions précédentes
    return Protocol::encodeCode(Prefix, o);
}

std::optional<Invitation> Invitation::fromCode(const QString &code)
{
    const QJsonObject o = Protocol::decodeCode(Prefix, code);
    if (o.value("v").toInt() != 3)
        return std::nullopt;

    Invitation inv;
    inv.secret = Protocol::fromB64(o.value("k"));
    inv.onion = o.value("o").toString();
    inv.nickname = Protocol::cleanNick(o.value("n").toString());
    inv.identityKey = Protocol::fromB64(o.value("i"));
    if (Protocol::isHexDigest(o.value("g").toString()))
        inv.groupId = o.value("g").toString();
    if (inv.secret.size() < 16 || inv.identityKey.size() != 32 || !Protocol::isValidOnion(inv.onion))
        return std::nullopt;
    return inv;
}
