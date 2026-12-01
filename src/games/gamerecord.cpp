#include "gamerecord.h"

#include "crypto.h"
#include "protocol.h"

namespace {

const QByteArray GameContext("p2pchat-game-v1");

bool shortName(const QJsonValue &v)
{
    return v.isString() && !v.toString().isEmpty() && v.toString().size() <= Games::MaxNameLength;
}

} // namespace

QByteArray Games::signingBytes(const QJsonObject &r)
{
    return Crypto::pack({GameContext, r.value("id").toString().toUtf8(), r.value("a").toString().toUtf8(),
                         game(r).toUtf8(), round(r).toUtf8(), kind(r).toUtf8(), payload(r).toUtf8(),
                         QByteArray::number(Protocol::Message::timestamp(r))});
}

QJsonObject Games::create(const QByteArray &identitySeed, const QString &authorOnion, const QString &game,
                          const QString &round, const QString &kind, const QString &payload, qint64 timestampMs)
{
    QJsonObject r{{"t", "game"},
                  {"id", QString::fromLatin1(Crypto::randomBytes(12).toHex())},
                  {"a", authorOnion},
                  {"gm", game},
                  {"rd", round},
                  {"k", kind},
                  {"d", payload},
                  {"ts", double(timestampMs)}};
    r.insert("s", Protocol::toB64(Ed25519::sign(identitySeed, signingBytes(r))));
    return r;
}

bool Games::isGame(const QJsonObject &obj)
{
    return obj.contains("gm");
}

bool Games::verify(const QJsonObject &r, const QByteArray &authorKey)
{
    return shortName(r.value("gm")) && shortName(r.value("rd")) && shortName(r.value("k")) && r.value("d").isString()
           && payload(r).size() <= MaxPayloadLength
           && Ed25519::verify(authorKey, signingBytes(r), Protocol::fromB64(r.value("s")));
}

QString Games::game(const QJsonObject &r)
{
    return r.value("gm").toString();
}

QString Games::round(const QJsonObject &r)
{
    return r.value("rd").toString();
}

QString Games::kind(const QJsonObject &r)
{
    return r.value("k").toString();
}

QString Games::payload(const QJsonObject &r)
{
    return r.value("d").toString();
}
