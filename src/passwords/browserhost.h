#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace Passwords {

// L'intermédiaire entre l'extension de navigateur et P2P Chat (cf. browserbridge.h).
//
// Le navigateur lance « p2pchat chrome-extension://<id>/ » (messagerie native) : ce processus, sans interface,
// relaie les messages de l'extension (entrée standard : longueur sur 4 octets, puis JSON) au P2P Chat déjà ouvert,
// par son socket local, et les réponses en sens inverse. P2P Chat fermé : {"error":"not-running"} ; {"t":"launch"}
// l'ouvre.
namespace BrowserHost {

inline constexpr char Name[] = "org.p2pchat.passwords";              // nom de l'intermédiaire pour le navigateur
inline constexpr char ExtensionId[] = "ccifciigfnlfchleiblhnclgfjnaapoe"; // fixé par la clé de son manifest.json

bool isHostCall(int argc, char *argv[]);    // lancé par le navigateur
int run(int argc, char *argv[]);            // relais, jusqu'à la fermeture de l'entrée standard
QString serverName(const QString &dataDir); // socket local de P2P Chat (dossier de données : un par utilisateur)

// Messagerie native : un message, et ceux qu'un flux d'octets contient (rest : le début du suivant)
QByteArray frame(const QJsonObject &message);
QList<QJsonObject> unframe(QByteArray &rest);

// Déclaration de l'intermédiaire (executable : ce programme) pour Chrome, Chromium, Brave et Edge : fichiers
// NativeMessagingHosts sous home (Linux, macOS) ; sous Windows, fichier dans dataDir et clés du registre. Renvoie
// où elle a été écrite.
QStringList install(const QString &executable, const QString &dataDir, const QString &home, QString *error = nullptr);
QJsonObject manifest(const QString &executable);

// L'extension (embarquée : resources/browser-extension) déposée dans dir, pour « Charger l'extension non
// empaquetée » ; ce qui y était est remplacé
bool extractExtension(const QString &dir, QString *error = nullptr);

} // namespace BrowserHost
} // namespace Passwords
