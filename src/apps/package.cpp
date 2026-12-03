#include "package.h"

#include "crypto.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>

namespace Apps {

namespace {

constexpr int ArchiveFormat = 1;
const char SignatureContext[] = "p2pchat-app-v1"; // ce que signe l'auteur : ce contexte et l'empreinte

bool readFile(const QString &path, QByteArray *out)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > Package::MaxBytes)
        return false;
    *out = f.readAll();
    return true;
}

// Chemins permis dans un paquet : manifest.json, app.js, assets/<nom> (sans sous-dossier)
bool allowedPath(const QString &path)
{
    static const QRegularExpression asset(QStringLiteral("^assets/[A-Za-z0-9][A-Za-z0-9._-]{0,63}$"));
    return path == QLatin1String("manifest.json") || path == QLatin1String("app.js") || asset.match(path).hasMatch();
}

std::nullopt_t fail(QString *error, const QString &why)
{
    if (error)
        *error = why;
    return std::nullopt;
}

QByteArray signedBytes(const QString &fingerprint)
{
    return Crypto::pack({QByteArray(SignatureContext), fingerprint.toLatin1()});
}

} // namespace

std::optional<Package> Package::fromFiles(const QMap<QString, QByteArray> &files, QString *error)
{
    qint64 size = 0;
    for (auto it = files.begin(); it != files.end(); ++it) {
        if (!allowedPath(it.key()))
            return fail(error, QStringLiteral("fichier non permis : « %1 »").arg(displayText(it.key(), 80)));
        size += it.value().size();
    }
    if (files.size() > MaxFiles || size > MaxBytes)
        return fail(error, QStringLiteral("paquet trop gros (%1 fichiers, %2 octets)").arg(files.size()).arg(size));
    if (!files.contains(QStringLiteral("manifest.json")))
        return fail(error, QStringLiteral("manifest.json introuvable"));
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(files.value(QStringLiteral("manifest.json")), &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject())
        return fail(error, QStringLiteral("manifest.json illisible"));
    const QJsonObject m = doc.object();
    Package p;
    p.id = m.value(QStringLiteral("id")).toString();
    const QString ui = QLocale().name().section(QLatin1Char('_'), 0, 0); // « fr », « en »…
    p.name = displayText(localized(m.value(QStringLiteral("name")), ui), 60);
    p.icon = displayText(m.value(QStringLiteral("icon")).toString(), 8);
    p.kind = displayText(m.value(QStringLiteral("kind")).toString(), 20);
    p.description = displayText(localized(m.value(QStringLiteral("description")), ui), 300);
    p.version = m.value(QStringLiteral("version")).toInt();
    p.api = m.value(QStringLiteral("api")).toInt();
    static const QRegularExpression language(QStringLiteral("^[a-z]{2,3}$"));
    const QString dictionary = m.value(QStringLiteral("dictionary")).toString();
    if (language.match(dictionary).hasMatch())
        p.dictionary = dictionary;
    p.size = size;
    if (!isId(p.id))
        return fail(error, QStringLiteral("identifiant invalide : « %1 »").arg(displayText(p.id, 40)));
    if (p.name.trimmed().isEmpty() || p.version < 1 || p.api < 1)
        return fail(error, QStringLiteral("manifeste incomplet"));
    if (p.api > Api)
        return fail(error, QStringLiteral("demande une version plus récente de l'application (contrat %1)").arg(p.api));
    if (!files.contains(QStringLiteral("app.js")))
        return fail(error, QStringLiteral("app.js introuvable"));
    p.source = QString::fromUtf8(files.value(QStringLiteral("app.js")));
    for (auto it = files.begin(); it != files.end(); ++it)
        if (it.key().startsWith(QLatin1String("assets/")))
            p.assets.insert(it.key().mid(7), it.value());
    return p;
}

QString Package::localized(const QJsonValue &value, const QString &language)
{
    if (!value.isObject())
        return value.toString();
    static const QRegularExpression code(QStringLiteral("^[a-z]{2,3}$"));
    const QJsonObject texts = value.toObject();
    auto usable = [&texts](const QString &key) {
        return code.match(key).hasMatch() && !texts.value(key).toString().trimmed().isEmpty();
    };
    if (usable(language))
        return texts.value(language).toString();
    if (usable(QStringLiteral("en")))
        return texts.value(QStringLiteral("en")).toString();
    for (auto it = texts.begin(); it != texts.end(); ++it) // dans l'ordre des codes
        if (usable(it.key()))
            return it.value().toString();
    return {};
}

bool Package::isId(const QString &id)
{
    static const QRegularExpression form(QStringLiteral("^[a-z0-9-]{1,32}$"));
    return form.match(id).hasMatch();
}

QString Package::displayText(const QString &text, int max)
{
    QString out;
    out.reserve(qMin(text.size(), max));
    for (const QChar c : text) {
        const char16_t u = c.unicode();
        const bool bidi = u == 0x061C || u == 0x200E || u == 0x200F || (u >= 0x202A && u <= 0x202E)
                          || (u >= 0x2066 && u <= 0x2069);
        if (c.isSpace() || u == 0x2028 || u == 0x2029)
            out += QLatin1Char(' ');
        else if (!bidi && c.category() != QChar::Other_Control)
            out += c;
    }
    out = out.simplified();
    if (out.size() > max)
        out.truncate(out.at(max - 1).isHighSurrogate() ? max - 1 : max);
    return out;
}

QMap<QString, QByteArray> Package::filesOf(const QString &dir, QString *error)
{
    QMap<QString, QByteArray> files;
    QByteArray bytes;
    for (const QString &name : {QStringLiteral("manifest.json"), QStringLiteral("app.js")})
        if (readFile(dir + QLatin1Char('/') + name, &bytes))
            files.insert(name, bytes);
    if (!files.contains(QStringLiteral("manifest.json"))) {
        if (error)
            *error = QStringLiteral("manifest.json introuvable");
        return {};
    }
    const QDir assets(dir + QStringLiteral("/assets"));
    for (const QString &name : assets.entryList(QDir::Files, QDir::Name)) {
        if (files.size() > MaxFiles) // fromFiles dira pourquoi
            break;
        if (readFile(assets.filePath(name), &bytes))
            files.insert(QStringLiteral("assets/") + name, bytes);
    }
    return files;
}

std::optional<Package> Package::fromDirectory(const QString &dir, QString *error)
{
    const QMap<QString, QByteArray> files = filesOf(dir, error);
    if (files.isEmpty())
        return std::nullopt;
    return fromFiles(files, error);
}

std::optional<Package> Package::builtIn(const QString &id, QString *error)
{
    return fromDirectory(QStringLiteral(":/apps/") + id, error);
}

QStringList Package::builtInIds()
{
    return QDir(QStringLiteral(":/apps")).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
}

QStringList Package::reservedIds()
{
    return builtInIds() << QString::fromLatin1(PlatformId);
}

QString Package::fingerprintOf(const QMap<QString, QByteArray> &files)
{
    QList<QByteArray> parts{QByteArray(SignatureContext)};
    for (auto it = files.begin(); it != files.end(); ++it) // QMap : triés par chemin
        parts << it.key().toUtf8() << it.value();
    return QString::fromLatin1(QCryptographicHash::hash(Crypto::pack(parts), QCryptographicHash::Sha256).toHex());
}

QByteArray Package::pack(const QMap<QString, QByteArray> &files, const QByteArray &personSeed, QString *error)
{
    if (!fromFiles(files, error))
        return {};
    const QByteArray author = Ed25519::publicKey(personSeed);
    const QByteArray signature = Ed25519::sign(personSeed, signedBytes(fingerprintOf(files)));
    if (author.isEmpty() || signature.isEmpty()) {
        if (error)
            *error = QStringLiteral("clé de l'auteur inutilisable");
        return {};
    }
    QJsonObject content;
    for (auto it = files.begin(); it != files.end(); ++it)
        content.insert(it.key(), QString::fromLatin1(it.value().toBase64()));
    return QJsonDocument(QJsonObject{{"format", ArchiveFormat},
                                     {"files", content},
                                     {"author", QString::fromLatin1(author.toBase64())},
                                     {"signature", QString::fromLatin1(signature.toBase64())}})
        .toJson(QJsonDocument::Indented);
}

std::optional<Package> Package::fromArchive(const QByteArray &archive, QString *error)
{
    // Base64 : un tiers de plus que le contenu, et le reste du JSON
    if (archive.size() > MaxBytes * 3 / 2 + 64 * 1024)
        return fail(error, QStringLiteral("fichier trop gros"));
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(archive, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject())
        return fail(error, QStringLiteral("ce n'est pas un paquet d'app"));
    const QJsonObject o = doc.object();
    if (o.value(QStringLiteral("format")).toInt() != ArchiveFormat)
        return fail(error, QStringLiteral("format de paquet inconnu (version plus récente de l'application ?)"));
    auto decode = [](const QJsonValue &v, bool *ok) {
        const auto r = QByteArray::fromBase64Encoding(v.toString().toLatin1(),
                                                      QByteArray::Base64Encoding
                                                          | QByteArray::AbortOnBase64DecodingErrors);
        *ok = v.isString() && r.decodingStatus == QByteArray::Base64DecodingStatus::Ok;
        return r.decoded;
    };
    bool ok = false;
    const QByteArray author = decode(o.value(QStringLiteral("author")), &ok);
    if (!ok || author.size() != 32)
        return fail(error, QStringLiteral("auteur illisible"));
    const QByteArray signature = decode(o.value(QStringLiteral("signature")), &ok);
    if (!ok || signature.size() != 64)
        return fail(error, QStringLiteral("signature illisible"));
    const QJsonObject content = o.value(QStringLiteral("files")).toObject();
    if (content.size() > MaxFiles)
        return fail(error, QStringLiteral("trop de fichiers"));
    QMap<QString, QByteArray> files;
    for (auto it = content.begin(); it != content.end(); ++it) {
        files.insert(it.key(), decode(it.value(), &ok));
        if (!ok)
            return fail(error, QStringLiteral("fichier illisible : « %1 »").arg(displayText(it.key(), 80)));
    }
    const QString fingerprint = fingerprintOf(files);
    if (!Ed25519::verify(author, signedBytes(fingerprint), signature))
        return fail(error, QStringLiteral("signature invalide : le paquet a été modifié après sa signature"));
    std::optional<Package> p = fromFiles(files, error);
    if (p) {
        p->fingerprint = fingerprint;
        p->author = author;
    }
    return p;
}

} // namespace Apps
