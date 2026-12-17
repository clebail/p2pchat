#pragma once
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>

#include <functional>

class QLocalServer;
class QLocalSocket;
class QSettings;

namespace Passwords {

class Store;
struct Entry;

// L'extension de navigateur (resources/browser-extension), par l'intermédiaire que le navigateur lance
// (cf. browserhost.h) : un socket local réservé à l'utilisateur, un objet JSON par ligne.
//
// Requêtes (« id » renvoyé tel quel dans la réponse ; « token » : celui reçu à l'association) :
//   {"t":"hello", "origin"}                 de l'intermédiaire, d'abord : l'extension qui l'a lancé
//   {"t":"status"}                          -> {"paired", "unlocked"}
//   {"t":"pair"}                            -> {"token"} une fois accepté dans P2P Chat, sinon {"error":"refused"} ;
//                                              seulement pour notre extension, une demande à la fois
//   {"t":"find", "url"}                     -> {"entries": [{vault, vaultName, entry, title, login, url}]}
//   {"t":"search", "q"}                     -> idem, dans tous les coffres lisibles
//   {"t":"fill", "vault", "entry", "url", "anywhere"}  -> {"login", "password"} ; pour un autre site que la page
//                                               seulement si l'utilisateur l'a choisi lui-même ("anywhere")
//   {"t":"save", "url", "title", "login", "password"}  -> {"entry"} dans le coffre personnel
//   {"t":"generate"}                        -> {"password"}
//   {"t":"unlock"}                          -> P2P Chat montre son gestionnaire, pour y être déverrouillé
// Sans jeton valable : {"error":"unpaired"} ; coffre verrouillé : {"error":"locked"}. Les jetons sont gardés en
// empreinte (passwords/browser), chiffrés avec la configuration.
class BrowserBridge : public QObject
{
    Q_OBJECT

public:
    struct Hooks
    {
        // Demander à l'utilisateur d'accepter l'extension (origin), puis appeler done
        std::function<void(const QString &origin, std::function<void(bool)> done)> approve;
        std::function<void()> showUnlock;
        std::function<QString(const QString &vault)> vaultName;
    };

    BrowserBridge(Store &store, QSettings &settings, const QString &serverName, Hooks hooks,
                  QObject *parent = nullptr);
    ~BrowserBridge() override;

    bool isListening() const;
    void forget(); // toutes les extensions associées oubliées

signals:
    void used(); // l'extension a lu ou écrit le coffre : le verrouillage pour inactivité attend

private:
    void onConnection();
    void onLine(QLocalSocket *socket, const QJsonObject &request);
    void reply(QLocalSocket *socket, const QJsonObject &request, QJsonObject answer);
    bool isPaired(const QString &origin, const QString &token) const;
    QJsonObject describe(const QString &vault, const Entry &e) const;

    Store &m_store;
    QSettings &m_settings;
    Hooks m_hooks;
    QLocalServer *m_server;
    QHash<QLocalSocket *, QString> m_origins; // annoncées par l'intermédiaire
    QHash<QLocalSocket *, qint64> m_unsent;   // réponses écrites, pas encore parties (cf. MaxUnread)
    bool m_asking = false;                     // une demande d'association attend sa réponse
};

} // namespace Passwords
