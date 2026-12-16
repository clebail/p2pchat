#include "protocol.h"

#include "crypto.h"
#include "filestore.h"

#include <QSet>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>

#include <cmath>

namespace {
constexpr auto B64Options = QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals;
const QByteArray MessageContext("p2pchat-msg-v1");
const QByteArray ReplyContext("p2pchat-reply-v1");
const QByteArray ImageContext("p2pchat-image-v1");
const QByteArray FileContext("p2pchat-file-v1");
const QByteArray ContentIdContext("p2pchat-id-v1");
const QString FilePlaceholderSuffix = QStringLiteral(" (mettez à jour P2P Chat pour le télécharger)");
constexpr int MaxImageB64 = 300 * 1024; // garde-fou avant décodage (l'image envoyée fait ≤ 150 Ko)
} // namespace

QStringList Protocol::missingFeatures(int peerVersion)
{
    static const QList<QPair<int, const char *>> features{{5, QT_TRANSLATE_NOOP("Protocol", "les citations")},
                                                          {6, QT_TRANSLATE_NOOP("Protocol", "les images")},
                                                          {7, QT_TRANSLATE_NOOP("Protocol", "les réactions")},
                                                          {8, QT_TRANSLATE_NOOP("Protocol", "les GIF animés")},
                                                          {9, QT_TRANSLATE_NOOP("Protocol", "les fichiers")},
                                                          {11, QT_TRANSLATE_NOOP("Protocol", "les exclusions et le renouvellement du secret")},
                                                          {12, QT_TRANSLATE_NOOP("Protocol", "les invitations directes et le nom des conversations")},
                                                          {13, QT_TRANSLATE_NOOP("Protocol", "les messages modifiés ou supprimés")},
                                                          {14, QT_TRANSLATE_NOOP("Protocol", "les avatars")},
                                                          {15, QT_TRANSLATE_NOOP("Protocol", "l'avatar des conversations")},
                                                          {16, QT_TRANSLATE_NOOP("Protocol", "les postes liés")},
                                                          {19, QT_TRANSLATE_NOOP("Protocol", "les jeux")}};
    QStringList missing;
    for (const auto &f : features)
        if (peerVersion < f.first)
            missing << QCoreApplication::translate("Protocol", f.second);
    return missing;
}

QString Protocol::cleanNick(const QString &nick)
{
    QString out;
    out.reserve(nick.size());
    for (const QChar c : nick) {
        const ushort u = c.unicode();
        // Ni contrôles, ni sauts de ligne, ni forçage du sens d'écriture (il retournerait aussi le texte qui suit)
        if (u >= 0x20 && !(u >= 0x7f && u <= 0x9f) && !(u >= 0x2028 && u <= 0x202e) && !(u >= 0x2066 && u <= 0x2069))
            out += c;
    }
    return out.left(MaxNickLength);
}

namespace {
constexpr auto CodeB64 = QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals;
}

QString Protocol::encodeCode(const QString &prefix, const QJsonObject &o)
{
    return prefix + QString::fromLatin1(QJsonDocument(o).toJson(QJsonDocument::Compact).toBase64(CodeB64));
}

QJsonObject Protocol::decodeCode(const QString &prefix, const QString &text)
{
    QString c = text;
    c.remove(QRegularExpression(QStringLiteral("\\s")));
    const int start = c.indexOf(prefix);
    if (start < 0)
        return {};
    c = c.mid(start + prefix.size());
    // Jusqu'au premier caractère qui n'est pas du base64url (ponctuation qui suit le code)
    int end = 0;
    while (end < c.size()) {
        const QChar ch = c.at(end);
        if (!((ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) || (ch >= QLatin1Char('a') && ch <= QLatin1Char('z'))
              || (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) || ch == QLatin1Char('_') || ch == QLatin1Char('-')))
            break;
        ++end;
    }
    const auto decoded =
        QByteArray::fromBase64Encoding(c.left(end).toLatin1(), CodeB64 | QByteArray::AbortOnBase64DecodingErrors);
    return decoded ? QJsonDocument::fromJson(*decoded).object() : QJsonObject();
}

bool Protocol::isValidOnion(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[a-z2-7]{56}\\.onion\\z"));
    return re.match(s).hasMatch();
}

qint64 Protocol::jsonInteger(const QJsonValue &v)
{
    return v.isDouble() && Message::validTimestamp(v.toDouble()) ? qint64(v.toDouble()) : 0;
}

bool Protocol::isHexDigest(const QString &s)
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{64}\\z"));
    return re.match(s).hasMatch();
}

QString Protocol::toB64(const QByteArray &b)
{
    return QString::fromLatin1(b.toBase64(B64Options));
}

QByteArray Protocol::fromB64(const QString &s)
{
    return QByteArray::fromBase64(s.toLatin1(), QByteArray::Base64UrlEncoding);
}

QByteArray Protocol::fromB64(const QJsonValue &v)
{
    return fromB64(v.toString());
}

QJsonObject Protocol::canonical(const QJsonObject &o, const QStringList &fields, const QStringList &base64)
{
    QJsonObject out;
    for (const QString &f : fields)
        if (o.contains(f))
            out.insert(f, o.value(f));
    for (const QString &f : base64)
        if (o.contains(f))
            out.insert(f, toB64(fromB64(o.value(f))));
    return out;
}

QByteArray Protocol::Message::signingBytes(const QJsonObject &m)
{
    return Crypto::pack({MessageContext, m.value("id").toString().toUtf8(), m.value("a").toString().toUtf8(),
                         m.value("n").toString().toUtf8(), m.value("x").toString().toUtf8(),
                         QByteArray::number(timestamp(m))});
}

QByteArray Protocol::Message::replySigningBytes(const QJsonObject &m)
{
    return Crypto::pack({ReplyContext, m.value("id").toString().toUtf8(), m.value("a").toString().toUtf8(),
                         m.value("n").toString().toUtf8(), m.value("x").toString().toUtf8(),
                         QByteArray::number(timestamp(m)), m.value("r").toString().toUtf8()});
}

const QString Protocol::Message::ImagePlaceholder =
    QStringLiteral("📷 Image (mettez à jour P2P Chat pour la voir)");

QByteArray Protocol::Message::imageSigningBytes(const QJsonObject &m, const QByteArray &image)
{
    return Crypto::pack({ImageContext, m.value("id").toString().toUtf8(), m.value("a").toString().toUtf8(),
                         QCryptographicHash::hash(image, QCryptographicHash::Sha256)});
}

namespace {
// Champs bruts, tels qu'envoyés : la signature ne dépend pas de la façon dont le JSON est réécrit
QList<QByteArray> fileFields(const QJsonObject &f)
{
    QByteArray chunks;
    for (const QJsonValue &v : f.value("c").toArray())
        chunks += v.toString().toLatin1() + ',';
    return {f.value("n").toString().toUtf8(), QByteArray::number(Protocol::jsonInteger(f.value("z"))),
            f.value("m").toString().toUtf8(), f.value("h").toString().toLatin1(), chunks};
}
} // namespace

QByteArray Protocol::Message::fileSigningBytes(const QJsonObject &m)
{
    return Crypto::pack(QList<QByteArray>{FileContext, m.value("id").toString().toUtf8(), m.value("a").toString().toUtf8()}
                        + fileFields(m.value("f").toObject()));
}

namespace {

// Valeur d'un champ, avec son type : absent, vide et faux restent différents
QByteArray typedValue(const QJsonValue &v)
{
    switch (v.type()) {
    case QJsonValue::Undefined:
        return "-";
    case QJsonValue::String:
        return "s" + v.toString().toUtf8();
    case QJsonValue::Bool:
        return v.toBool() ? "b1" : "b0";
    case QJsonValue::Double:
        return "n" + QByteArray::number(Protocol::jsonInteger(v));
    default:
        return "?"; // aucun de nos champs
    }
}

QString contentId(const QJsonObject &o)
{
    // Tous les champs de tous les enregistrements (message, réaction, modification, jeu) : en ajouter un en changerait
    // la nature. Le pseudo, le texte… sont pris bruts, tels qu'envoyés. Pas les signatures, qui portent sur
    // l'identifiant, ni "t" et "mine", qui ne sont pas les mêmes dans l'historique
    QList<QByteArray> parts{ContentIdContext};
    for (const char *key : {"nc", "a", "n", "x", "ts", "r", "m", "re", "on", "ed", "del", "gm", "rd", "k", "d"})
        parts << typedValue(o.value(QLatin1String(key)));
    parts << (o.contains("img") ? QCryptographicHash::hash(Protocol::fromB64(o.value("img")), QCryptographicHash::Sha256)
                                : QByteArray());
    parts << (o.contains("f") ? Crypto::pack(fileFields(o.value("f").toObject())) : QByteArray());
    return Protocol::Message::ContentIdPrefix
           + Protocol::toB64(QCryptographicHash::hash(Crypto::pack(parts), QCryptographicHash::Sha256));
}

} // namespace

QJsonObject Protocol::Message::knownFields(const QJsonObject &record)
{
    static const QSet<QString> known{"t",  "id", "nc", "a",  "n",  "x",  "ts", "s",   "r",  "sr", "img", "si", "f",
                                     "sf", "sg", "m",  "re", "on", "ed", "del", "gm", "rd", "k",  "d"};
    static const QSet<QString> knownFile{"n", "z", "m", "h", "c"};
    const auto keep = [](QJsonObject o, const QSet<QString> &names) {
        for (auto it = o.begin(); it != o.end();)
            it = names.contains(it.key()) ? std::next(it) : o.erase(it);
        return o;
    };
    QJsonObject out = keep(record, known);
    if (out.contains("f"))
        out.insert("f", keep(out.value("f").toObject(), knownFile));
    return out;
}

void Protocol::Message::assignContentId(QJsonObject &record)
{
    record.insert("nc", toB64(Crypto::randomBytes(12)));
    record.insert("id", contentId(record));
}

bool Protocol::Message::hasContentId(const QJsonObject &record)
{
    return id(record).startsWith(ContentIdPrefix);
}

bool Protocol::Message::isIntact(const QJsonObject &m, const QByteArray &authorKey)
{
    if (!hasContentId(m))
        return true;
    // Signature d'une pièce jointe abîmée en route : elle serait masquée, comme si on l'avait retirée
    const auto signedBy = [&](const char *key, const QByteArray &bytes) {
        return Ed25519::verify(authorKey, bytes, fromB64(m.value(QLatin1String(key))));
    };
    return id(m) == contentId(m) && (!m.contains("r") || signedBy("sr", replySigningBytes(m)))
           && (!m.contains("img") || signedBy("si", imageSigningBytes(m, fromB64(m.value("img")))))
           && (!m.contains("f") || signedBy("sf", fileSigningBytes(m)));
}

QString Protocol::Message::filePlaceholder(const QJsonObject &fileInfo)
{
    return QStringLiteral("📎 %1, %2")
               .arg(Files::sanitizeName(fileInfo.value("n").toString()),
                    Files::formatSize(Protocol::jsonInteger(fileInfo.value("z"))))
           + FilePlaceholderSuffix;
}

QJsonObject Protocol::Message::create(const QByteArray &identitySeed, const QString &authorOnion,
                                      const QString &nick, const QString &text, qint64 timestampMs,
                                      const Extras &extras)
{
    const QString shown = !text.isEmpty()           ? text
                          : !extras.image.isEmpty() ? ImagePlaceholder
                          : !extras.file.isEmpty()  ? filePlaceholder(extras.file)
                                                    : text;
    QJsonObject m{{"t", "msg"}, {"a", authorOnion}, {"n", nick}, {"x", shown}, {"ts", double(timestampMs)}};
    if (!extras.replyTo.isEmpty())
        m.insert("r", extras.replyTo.left(MaxIdLength));
    if (!extras.image.isEmpty())
        m.insert("img", toB64(extras.image));
    if (!extras.file.isEmpty())
        m.insert("f", extras.file);
    assignContentId(m);
    m.insert("s", toB64(Ed25519::sign(identitySeed, signingBytes(m))));
    if (m.contains("r"))
        m.insert("sr", toB64(Ed25519::sign(identitySeed, replySigningBytes(m))));
    if (m.contains("img"))
        m.insert("si", toB64(Ed25519::sign(identitySeed, imageSigningBytes(m, extras.image))));
    if (m.contains("f"))
        m.insert("sf", toB64(Ed25519::sign(identitySeed, fileSigningBytes(m))));
    return m;
}

bool Protocol::Message::verify(const QJsonObject &m, const QByteArray &authorKey)
{
    return m.contains("s") && Ed25519::verify(authorKey, signingBytes(m), fromB64(m.value("s")));
}

bool Protocol::Message::wellFormed(const QJsonObject &m, qint64 nowMs)
{
    const QString i = id(m);
    const QJsonValue ts = m.value("ts");
    return !i.isEmpty() && i.size() <= MaxIdLength && ts.isDouble() && validTimestamp(ts.toDouble())
           && timestamp(m) <= nowMs + MaxClockSkewMs
           && QJsonDocument(m).toJson(QJsonDocument::Compact).size() <= MaxRecordBytes;
}

namespace {
const QByteArray GroupContext = QByteArrayLiteral("p2pchat-group-binding-v1");
}

void Protocol::Message::bindToGroup(QJsonObject &record, const QByteArray &identitySeed, const QString &groupId)
{
    if (groupId.isEmpty())
        return;
    const QByteArray bytes = Crypto::pack({GroupContext, id(record).toUtf8(), groupId.toUtf8()});
    record.insert("sg", toB64(Ed25519::sign(identitySeed, bytes)));
}

Protocol::Message::Binding Protocol::Message::groupBinding(const QJsonObject &record, const QByteArray &authorKey,
                                                           const QString &groupId)
{
    if (!record.contains("sg"))
        return Binding::Missing;
    const QByteArray bytes = Crypto::pack({GroupContext, id(record).toUtf8(), groupId.toUtf8()});
    return Ed25519::verify(authorKey, bytes, fromB64(record.value("sg"))) ? Binding::Bound : Binding::Foreign;
}

QString Protocol::Message::id(const QJsonObject &m)
{
    return m.value("id").toString();
}

bool Protocol::Message::validTimestamp(double ms)
{
    return std::isfinite(ms) && ms >= 0 && ms <= double(MaxTimestampMs);
}

qint64 Protocol::Message::timestamp(const QJsonObject &m)
{
    return jsonInteger(m.value("ts")); // 0 : date absente ou douteuse
}

QString Protocol::Message::verifiedReplyTo(const QJsonObject &m, const QByteArray &authorKey)
{
    const QString r = m.value("r").toString();
    if (r.isEmpty() || r.size() > MaxIdLength || !m.contains("sr"))
        return {};
    return Ed25519::verify(authorKey, replySigningBytes(m), fromB64(m.value("sr"))) ? r : QString();
}

QByteArray Protocol::Message::verifiedImage(const QJsonObject &m, const QByteArray &authorKey)
{
    const QString encoded = m.value("img").toString();
    if (encoded.isEmpty() || encoded.size() > MaxImageB64 || !m.contains("si"))
        return {};
    const QByteArray image = fromB64(encoded);
    return Ed25519::verify(authorKey, imageSigningBytes(m, image), fromB64(m.value("si"))) ? image : QByteArray();
}

std::optional<Files::FileInfo> Protocol::Message::verifiedFile(const QJsonObject &m, const QByteArray &authorKey)
{
    if (!m.value("f").isObject() || !m.contains("sf"))
        return std::nullopt;
    if (!Ed25519::verify(authorKey, fileSigningBytes(m), fromB64(m.value("sf"))))
        return std::nullopt;
    return Files::FileInfo::fromJson(m.value("f").toObject());
}

QString Protocol::Message::caption(const QJsonObject &m, bool hasAttachment)
{
    const QString x = m.value("x").toString();
    if (hasAttachment
        && (x == ImagePlaceholder || (m.value("f").isObject() && x == filePlaceholder(m.value("f").toObject()))))
        return {};
    return x;
}
