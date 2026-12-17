#include "browserbridge.h"

#include "browserhost.h"

#include "crypto.h"
#include "groupstore.h"
#include "passwordstore.h"
#include "passwordtools.h"
#include "protocol.h"

#include <QCryptographicHash>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QSettings>

namespace Passwords {

namespace {

const QString TokensKey = QStringLiteral("passwords/browser"); // empreinte du jeton -> extension
constexpr qint64 MaxLine = 1024 * 1024;                         // une requête, au plus
// Réponses en attente d'un client qui ne lit pas : au-delà, coupé (un client qui enverrait des requêtes sans fin,
// sans lire, nous ferait grossir sans limite)
constexpr qint64 MaxUnread = 16 * 1024 * 1024;

// La seule extension qu'on associe : la nôtre (son identifiant est fixé par la clé de son manifest.json). L'origine
// vient de l'intermédiaire, mais n'importe quel programme de l'utilisateur peut l'annoncer : un texte libre se
// serait glissé dans la question posée (retours à la ligne, « P2P Chat a vérifié cette extension »…)
bool isOurExtension(const QString &origin)
{
    return origin == QStringLiteral("chrome-extension://%1/").arg(QLatin1String(BrowserHost::ExtensionId));
}

QString digest(const QString &token)
{
    return QString::fromLatin1(QCryptographicHash::hash(token.toUtf8(), QCryptographicHash::Sha256).toHex());
}

QJsonObject tokens(const QSettings &settings)
{
    return QJsonDocument::fromJson(GroupStore::readPrivate(settings, TokensKey)).object();
}

} // namespace

BrowserBridge::BrowserBridge(Store &store, QSettings &settings, const QString &serverName, Hooks hooks,
                             QObject *parent)
    : QObject(parent), m_store(store), m_settings(settings), m_hooks(std::move(hooks)), m_server(new QLocalServer(this))
{
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(serverName); // reste d'une instance plantée (une seule instance : cf. singleinstance.h)
    if (!m_server->listen(serverName))
        qWarning().noquote() << "[mots de passe] extension de navigateur indisponible :" << m_server->errorString();
    connect(m_server, &QLocalServer::newConnection, this, &BrowserBridge::onConnection);
}

BrowserBridge::~BrowserBridge()
{
    m_server->close();
}

bool BrowserBridge::isListening() const
{
    return m_server->isListening();
}

void BrowserBridge::forget()
{
    m_settings.remove(TokensKey);
}

void BrowserBridge::onConnection()
{
    while (QLocalSocket *socket = m_server->nextPendingConnection()) {
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        connect(socket, &QObject::destroyed, this, [this, socket] {
            m_origins.remove(socket);
            m_unsent.remove(socket);
        });
        connect(socket, &QLocalSocket::bytesWritten, this, [this, socket](qint64 n) { m_unsent[socket] -= n; });
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
            // Coupé en route (cf. reply) : le reste n'est pas traité
            while (socket->state() == QLocalSocket::ConnectedState && socket->canReadLine()) {
                const QJsonObject request = QJsonDocument::fromJson(socket->readLine()).object();
                if (!request.isEmpty())
                    onLine(socket, request);
            }
            if (socket->bytesAvailable() > MaxLine)
                socket->abort(); // pas une requête de l'extension
        });
    }
}

bool BrowserBridge::isPaired(const QString &origin, const QString &token) const
{
    return !origin.isEmpty() && !token.isEmpty() && tokens(m_settings).value(digest(token)).toString() == origin;
}

QJsonObject BrowserBridge::describe(const QString &vault, const Entry &e) const
{
    return {{"vault", vault},
            {"vaultName", m_hooks.vaultName ? m_hooks.vaultName(vault) : vault},
            {"entry", e.id},
            {"title", e.title},
            {"login", e.login},
            {"url", e.url}};
}

void BrowserBridge::reply(QLocalSocket *socket, const QJsonObject &request, QJsonObject answer)
{
    if (request.contains("id"))
        answer.insert("id", request.value("id"));
    const QByteArray line = QJsonDocument(answer).toJson(QJsonDocument::Compact) + '\n';
    socket->write(line);
    // Compté par nous : sous Windows (tubes nommés), bytesToWrite ne grossit pas quand le client ne lit plus
    qint64 &unsent = m_unsent[socket];
    unsent += line.size();
    if (qMax(unsent, socket->bytesToWrite()) > MaxUnread)
        socket->abort();
}

void BrowserBridge::onLine(QLocalSocket *socket, const QJsonObject &request)
{
    const QString type = request.value("t").toString();
    if (type == "hello") {
        if (!m_origins.contains(socket)) // annoncée une fois, par l'intermédiaire
            m_origins.insert(socket, request.value("origin").toString());
        return;
    }
    const QString origin = m_origins.value(socket);
    const bool paired = isPaired(origin, request.value("token").toString());
    if (type == "status") {
        reply(socket, request, {{"paired", paired}, {"unlocked", m_store.isUnlocked()}});
        return;
    }
    if (type == "pair") {
        // Une question à la fois : des demandes en rafale ouvriraient autant de fenêtres
        if (!isOurExtension(origin) || !m_hooks.approve || m_asking) {
            reply(socket, request, {{"error", "refused"}});
            return;
        }
        m_asking = true;
        QPointer<QLocalSocket> guard(socket);
        m_hooks.approve(origin, [this, guard, request, origin](bool accepted) {
            m_asking = false;
            if (!guard)
                return;
            if (!accepted) {
                reply(guard, request, {{"error", "refused"}});
                return;
            }
            const QString token = Protocol::toB64(Crypto::randomBytes(32));
            QJsonObject all = tokens(m_settings);
            all.insert(digest(token), origin);
            GroupStore::writePrivate(m_settings, TokensKey, QJsonDocument(all).toJson(QJsonDocument::Compact));
            reply(guard, request, {{"token", token}});
        });
        return;
    }
    if (!paired) {
        reply(socket, request, {{"error", "unpaired"}});
        return;
    }
    if (type == "unlock") {
        if (m_hooks.showUnlock)
            m_hooks.showUnlock();
        reply(socket, request, {{"ok", true}});
        return;
    }
    if (type == "generate") {
        reply(socket, request, {{"password", generate()}});
        return;
    }
    if (!m_store.isUnlocked()) {
        reply(socket, request, {{"error", "locked"}});
        return;
    }
    emit used();
    const QString url = request.value("url").toString();
    if (type == "find" || type == "search") {
        const QString query = request.value("q").toString().trimmed();
        QJsonArray found;
        for (const QString &vault : m_store.existingVaults())
            for (const Entry &e : m_store.entries(vault)) {
                const bool hit = type == "find" ? siteMatches(e.url, url)
                                                : !query.isEmpty() && (e.title.contains(query, Qt::CaseInsensitive) ||
                                                                       e.url.contains(query, Qt::CaseInsensitive) ||
                                                                       e.login.contains(query, Qt::CaseInsensitive));
                if (hit)
                    found.append(describe(vault, e));
            }
        reply(socket, request, {{"entries", found}});
    } else if (type == "fill") {
        const QString vault = request.value("vault").toString(), id = request.value("entry").toString();
        for (const Entry &e : m_store.entries(vault))
            if (e.id == id) {
                if (!siteMatches(e.url, url) && !request.value("anywhere").toBool()) {
                    reply(socket, request, {{"error", "other-site"}});
                    return;
                }
                reply(socket, request, {{"login", e.login}, {"password", e.password}});
                return;
            }
        reply(socket, request, {{"error", "unknown"}});
    } else if (type == "save") {
        Entry e;
        e.url = url;
        e.title = request.value("title").toString().trimmed();
        if (e.title.isEmpty())
            e.title = siteHost(url);
        e.login = request.value("login").toString();
        e.password = request.value("password").toString();
        if (e.title.isEmpty() || (e.login.isEmpty() && e.password.isEmpty()) || !m_store.put(personal(), e))
            reply(socket, request, {{"error", "refused"}});
        else
            reply(socket, request, {{"entry", e.id}});
    } else {
        reply(socket, request, {{"error", "unknown-request"}});
    }
}

} // namespace Passwords
