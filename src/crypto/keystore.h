#pragma once
#include <QByteArray>
#include <QString>

#include <memory>

// Trousseau du système, qui garde la clé maîtresse de P2P Chat (cf. vault.h) :
//   - Linux : Secret Service (GNOME Keyring, KWallet…) par libsecret, si elle était là à la compilation ;
//   - macOS : Trousseau (Keychain) de la session ;
//   - Windows : DPAPI, la clé est chiffrée pour le compte Windows et rangée à côté de la configuration.
class KeyStore
{
public:
    enum Status {
        Ok,
        NotFound,    // le trousseau répond, mais n'a pas (encore) de clé pour cette configuration
        Unavailable, // pas de trousseau sur ce poste (pas de Secret Service, compilé sans libsecret…)
        Failed,      // le trousseau a refusé (verrouillé, accès refusé, déverrouillage annulé…)
    };

    virtual ~KeyStore() = default;
    virtual Status load(QByteArray &key, QString *error) = 0;
    virtual Status save(const QByteArray &key, QString *error) = 0;

    // Trousseau de ce système, pour la configuration settingsFile (une clé par fichier de configuration)
    static std::unique_ptr<KeyStore> system(const QString &settingsFile);
};
