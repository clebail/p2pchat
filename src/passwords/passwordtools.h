#pragma once
#include "passwordstore.h"

#include <QByteArray>
#include <QList>
#include <QString>

class GroupStore;

namespace Passwords {

// Mot de passe tiré au hasard (Crypto::randomBytes, sans biais) : lettres, chiffres, et symboles si demandé
QString generate(int length = 20, bool symbols = true);

// Le site d'une adresse (« https://www.Exemple.fr:8443/x » ou « exemple.fr » : « exemple.fr ») : hôte en minuscules,
// sans « www. » ; vide si ce n'est pas un site web
QString siteHost(const QString &url);
// L'entrée (entryUrl) vaut-elle pour la page (pageUrl) : même site, ou page sur un de ses sous-domaines (« www. »
// n'élargit pas l'entrée), et jamais une entrée https (ou sans schéma) pour une page http
bool siteMatches(const QString &entryUrl, const QString &pageUrl);

// Export CSV d'un autre gestionnaire (RoboForm, Bitwarden, Chrome, Firefox, KeePassXC…) : colonnes reconnues par
// leur en-tête (Name / Url / Login / Pwd / Note de RoboForm, name / login_uri / login_username / login_password de
// Bitwarden…), UTF-8 ou UTF-16. Les lignes sans identifiant, mot de passe ni note sont ignorées. error : pourquoi
// rien n'a pu être lu.
QList<Entry> parseCsv(const QByteArray &data, QString *error = nullptr);

// Les droits sur les coffres : le personnel à nos postes liés (cf. person.h, d'après les certificats de identity) ;
// celui d'une conversation aux postes de ses membres (conversation : son état, d'après l'identifiant du groupe ;
// groups : les conversations de ce poste)
class DeviceDirectory : public Directory
{
public:
    using Lookup = std::function<const GroupStore *(const QString &groupId)>;
    DeviceDirectory(GroupStore &identity, std::function<QString()> ownDevice, Lookup conversation = {},
                    std::function<QStringList()> groups = {});
    QString ownDevice() const override;
    QByteArray ownSigningSeed() const override;
    QByteArray signingKey(const QString &device) const override;
    bool allowed(const QString &vault, const QString &device) const override;
    QStringList vaults() const override;

private:
    GroupStore &m_identity;
    std::function<QString()> m_ownDevice;
    Lookup m_conversation;
    std::function<QStringList()> m_groups;
};

} // namespace Passwords
