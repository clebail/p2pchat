#pragma once
#include <QString>

// Nom d'un socket local (QLocalServer) propre à l'utilisateur et à son dossier de données.
//
// Sous Unix, un nom relatif place le socket dans /tmp, sous un nom qu'on devine : un autre utilisateur de la
// machine pouvait l'y créer avant nous, et l'instance unique ou l'extension de navigateur se seraient adressées à
// lui (jeton d'appairage, requêtes de mots de passe). Le socket va donc dans le dossier d'exécution de
// l'utilisateur ($XDG_RUNTIME_DIR, ~/Library/Caches/TemporaryItems sous macOS), à lui seul. Sous Windows (tube
// nommé) et Android (pas de /tmp), le nom reste court.
namespace LocalName {

// prefix + empreinte courte du dossier de données, dans un dossier privé quand il y en a un
QString forDataDir(const QString &prefix, const QString &dataDir);

// Dossier où sont créés les sockets ; vide : aucun dossier privé utilisable (le nom reste relatif)
QString privateDir();

} // namespace LocalName
