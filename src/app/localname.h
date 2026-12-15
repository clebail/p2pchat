#pragma once
#include <QString>

class QLocalSocket;

// Nom d'un socket local (QLocalServer) propre à l'utilisateur et à son dossier de données.
//
// Sous Unix, un nom relatif place le socket dans /tmp, sous un nom qu'on devine : un autre utilisateur de la
// machine pouvait l'y créer avant nous, et l'instance unique ou l'extension de navigateur se seraient adressées à
// lui (jeton d'appairage, requêtes de mots de passe). Le socket va donc dans le dossier d'exécution de
// l'utilisateur ($XDG_RUNTIME_DIR, ~/Library/Caches/TemporaryItems sous macOS), à lui seul. Sous Windows (tube
// nommé), le nom reste court, et le client vérifie que le serveur tourne sous son compte (serverIsOurs) ; sous
// Android (pas de /tmp), le nom reste court.
namespace LocalName {

// prefix + empreinte courte du dossier de données, dans un dossier privé quand il y en a un
QString forDataDir(const QString &prefix, const QString &dataDir);

// Dossier où sont créés les sockets ; vide : aucun dossier privé utilisable (le nom reste relatif)
QString privateDir();

// Le serveur au bout de ce socket connecté tourne-t-il sous notre compte ? Sous Windows, le nom d'un tube se devine
// et un autre compte de la machine pouvait le créer avant nous : on ne lui confie rien (jeton de l'extension,
// demande d'affichage). Ailleurs, le dossier privé suffit : toujours vrai
bool serverIsOurs(const QLocalSocket &socket);

} // namespace LocalName
