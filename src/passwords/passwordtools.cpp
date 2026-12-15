#include "passwordtools.h"

#include "crypto.h"
#include "groupstore.h"

#include <QCoreApplication>
#include <QUrl>

namespace Passwords {

// ---------------------------------------------------------------- Générateur

QString generate(int length, bool symbols)
{
    static const QString letters = QStringLiteral("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
    static const QString digits = QStringLiteral("0123456789");
    static const QString marks = QStringLiteral("!#$%&()*+-./:;<=>?@[]^_{|}~");
    const QString alphabet = letters + digits + (symbols ? marks : QString());
    length = qBound(8, length, 128);
    // Octets tirés au-delà du dernier multiple de la taille de l'alphabet : rejetés (sinon, des caractères plus
    // fréquents que d'autres)
    const int limit = 256 - 256 % int(alphabet.size());
    for (;;) {
        QString out;
        while (out.size() < length) {
            for (const char c : Crypto::randomBytes(length)) {
                const int b = int(uchar(c));
                if (b < limit && out.size() < length)
                    out += alphabet.at(b % int(alphabet.size()));
            }
        }
        // Chaque sorte de caractère au moins une fois (les sites qui l'exigent)
        const auto has = [&out](const QString &set) {
            for (const QChar c : out)
                if (set.contains(c))
                    return true;
            return false;
        };
        if (has(letters) && has(digits) && (!symbols || has(marks)))
            return out;
    }
}

// ---------------------------------------------------------------- Import CSV

namespace {

struct Site
{
    QString scheme, host; // host vide : pas un site web
};

// Sans schéma (« exemple.fr ») : https
Site site(const QString &url)
{
    const QString text = url.trimmed();
    if (text.isEmpty())
        return {};
    QUrl u(text.contains(QLatin1String("://")) ? text : QStringLiteral("https://") + text);
    if (u.scheme() != QLatin1String("http") && u.scheme() != QLatin1String("https"))
        return {};
    QString host = u.host().toLower();
    if (host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if (!host.contains(QLatin1Char('.')) && host != QLatin1String("localhost"))
        return {};
    return {u.scheme(), host};
}

QString withoutWww(const QString &host)
{
    return host.startsWith(QLatin1String("www.")) ? host.mid(4) : host;
}

} // namespace

QString siteHost(const QString &url)
{
    return withoutWww(site(url).host);
}

bool siteMatches(const QString &entryUrl, const QString &pageUrl)
{
    const Site entry = site(entryUrl), page = site(pageUrl);
    if (entry.host.isEmpty() || page.host.isEmpty())
        return false;
    // Une page en clair ne reçoit que ce qui a été enregistré pour une page en clair (sauf sur ce poste même)
    if (page.scheme == QLatin1String("http") && entry.scheme != QLatin1String("http")
        && page.host != QLatin1String("localhost"))
        return false;
    // « www. » ôté de la page seulement : l'entrée « www.github.io » ne vaut pas pour tous les sites de github.io
    const QString pageHost = withoutWww(page.host);
    return pageHost == withoutWww(entry.host) || pageHost.endsWith(QLatin1Char('.') + entry.host);
}

namespace {

QString decode(const QByteArray &data)
{
    if (data.startsWith("\xff\xfe") || data.startsWith("\xfe\xff")) { // UTF-16 (avec marque d'ordre des octets)
        const bool little = data.startsWith("\xff\xfe");
        QString out;
        out.reserve(int(data.size()) / 2);
        for (int i = 2; i + 1 < data.size(); i += 2) {
            const ushort lo = uchar(data.at(little ? i : i + 1)), hi = uchar(data.at(little ? i + 1 : i));
            out += QChar(ushort(lo | (hi << 8)));
        }
        return out;
    }
    QString text = QString::fromUtf8(data);
    if (text.startsWith(QChar(0xfeff)))
        text.remove(0, 1);
    return text;
}

// RFC 4180 : champs entre guillemets (avec "" pour un guillemet, et des retours à la ligne), séparateur donné
QList<QStringList> rows(const QString &text, QChar separator)
{
    QList<QStringList> out;
    QStringList row;
    QString field;
    bool quoted = false, any = false;
    for (int i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (quoted) {
            if (c == QLatin1Char('"')) {
                if (i + 1 < text.size() && text.at(i + 1) == QLatin1Char('"')) {
                    field += c;
                    ++i;
                } else {
                    quoted = false;
                }
            } else {
                field += c;
            }
        } else if (c == QLatin1Char('"')) {
            quoted = true;
            any = true;
        } else if (c == separator) {
            row << field;
            field.clear();
            any = true;
        } else if (c == QLatin1Char('\n') || c == QLatin1Char('\r')) {
            if (c == QLatin1Char('\r') && i + 1 < text.size() && text.at(i + 1) == QLatin1Char('\n'))
                ++i;
            if (any || !field.isEmpty()) {
                row << field;
                out << row;
            }
            row.clear();
            field.clear();
            any = false;
        } else {
            field += c;
            any = true;
        }
    }
    if (any || !field.isEmpty()) {
        row << field;
        out << row;
    }
    return out;
}

int column(const QStringList &header, std::initializer_list<const char *> names)
{
    for (const char *name : names)
        for (int i = 0; i < header.size(); ++i)
            if (header.at(i).trimmed().compare(QLatin1String(name), Qt::CaseInsensitive) == 0)
                return i;
    return -1;
}

} // namespace

QList<Entry> parseCsv(const QByteArray &data, QString *error)
{
    const QString text = decode(data);
    // Séparateur : celui qui apparaît le plus dans la première ligne (virgule, point-virgule, tabulation)
    const QString first = text.left(text.indexOf(QLatin1Char('\n')));
    QChar separator = QLatin1Char(',');
    for (const QChar s : {QLatin1Char(';'), QLatin1Char('\t')})
        if (first.count(s) > first.count(separator))
            separator = s;
    const QList<QStringList> table = rows(text, separator);
    if (table.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("Passwords", "Le fichier est vide.");
        return {};
    }
    const QStringList header = table.first();
    const int title = column(header, {"name", "title", "nom", "titre"});
    const int url = column(header, {"url", "login_uri", "uri", "website", "web site", "site", "matchurl"});
    const int login = column(header, {"login", "username", "login_username", "user name", "user", "identifiant",
                                      "email"});
    const int password = column(header, {"pwd", "password", "login_password", "mot de passe"});
    const int notes = column(header, {"note", "notes", "extra", "comments", "comment"});
    if (password < 0 && notes < 0) {
        if (error)
            *error = QCoreApplication::translate(
                "Passwords", "Colonnes non reconnues : la première ligne doit nommer les colonnes (Name, Url, "
                             "Login, Pwd, Note…).");
        return {};
    }
    const auto cell = [](const QStringList &row, int i) { return i >= 0 && i < row.size() ? row.at(i) : QString(); };
    QList<Entry> out;
    for (int r = 1; r < table.size() && out.size() < MaxEntries; ++r) {
        const QStringList &row = table.at(r);
        Entry e;
        e.title = cell(row, title).trimmed();
        e.url = cell(row, url).trimmed();
        e.login = cell(row, login).trimmed();
        e.password = cell(row, password);
        e.notes = cell(row, notes).trimmed();
        if (e.login.isEmpty() && e.password.isEmpty() && e.notes.isEmpty())
            continue;
        if (e.title.isEmpty()) {
            const QUrl u = QUrl::fromUserInput(e.url);
            e.title = u.host().isEmpty() ? e.url : u.host();
        }
        out << e;
    }
    if (out.isEmpty() && error)
        *error = QCoreApplication::translate("Passwords", "Aucune entrée trouvée dans le fichier.");
    return out;
}

// ---------------------------------------------------------------- Droits

DeviceDirectory::DeviceDirectory(GroupStore &identity, std::function<QString()> ownDevice, Lookup conversation,
                                 std::function<QStringList()> groups)
    : m_identity(identity), m_ownDevice(std::move(ownDevice)), m_conversation(std::move(conversation)),
      m_groups(std::move(groups))
{
}

QString DeviceDirectory::ownDevice() const
{
    return m_ownDevice();
}

QByteArray DeviceDirectory::ownSigningSeed() const
{
    return m_identity.identitySeed();
}

QByteArray DeviceDirectory::signingKey(const QString &device) const
{
    return m_identity.pinnedKey(device); // trousseau commun : nos postes et les membres de nos conversations
}

bool DeviceDirectory::allowed(const QString &vault, const QString &device) const
{
    if (device.isEmpty() || vault.isEmpty())
        return false;
    if (vault == personal())
        return device == ownDevice() || m_identity.isMyDevice(device);
    const GroupStore *conversation = m_conversation ? m_conversation(vault) : nullptr;
    return conversation && conversation->inGroup() && (device == ownDevice() || conversation->isMember(device));
}

QStringList DeviceDirectory::vaults() const
{
    QStringList out{personal()};
    if (m_groups)
        for (const QString &g : m_groups())
            if (!g.isEmpty() && g != personal() && !out.contains(g))
                out << g;
    return out;
}

} // namespace Passwords
