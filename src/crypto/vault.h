#pragma once
#include <QByteArray>
#include <QCoreApplication>
#include <QString>
#include <QVariant>

#include <functional>

class KeyStore;
class QSettings;

// Chiffrement des données au repos. Une clé maîtresse aléatoire (32 octets), gardée par le trousseau du système
// (cf. keystore.h) ; une clé par usage en est dérivée (Crypto::deriveKey).
//
// Usages : la configuration (secrets, pseudos, membres… cf. GroupStore), rangée sous la forme
// « sealed:v2:<base64> », et l'historique (cf. history.h). Chaque valeur est liée au nom de sa clé (données
// authentifiées) : déplacée sous un autre nom, elle n'est plus lisible. Les valeurs « sealed:v1: » d'avant, sans ce
// lien, sont relues puis rechiffrées à l'ouverture du coffre ; ensuite, plus aucune n'est acceptée. La configuration
// garde :
//   vault/enabled  des secrets ont été chiffrés : sans la clé, rien n'est lisible
//   vault/check    une valeur connue, chiffrée : la clé du trousseau est bien celle de cette configuration
//   vault/bound    toutes les valeurs sont liées à leur nom (« sealed:v1: » refusées)
//
// Le coffre ouvert est commun à tout le programme (current()) ; sans lui, tout reste en clair.
class Vault
{
    Q_DECLARE_TR_FUNCTIONS(Vault)

public:
    enum Status {
        Ready,       // clé chargée (ou créée) ; les secrets de la configuration sont chiffrés
        Unavailable, // pas de trousseau, et rien n'a jamais été chiffré : la configuration reste en clair
        Locked,      // configuration chiffrée, mais clé introuvable, refusée ou fausse : rien n'est lisible
    };

    // Ouvre le coffre de cette configuration : charge la clé, ou la crée au premier lancement. Une fois la clé
    // prête, seal (cf. GroupStore::sealPrivate) chiffre ce qui est encore en clair. store nul : pas de trousseau.
    static Status open(QSettings &settings, KeyStore *store, const std::function<void(QSettings &)> &seal,
                       QString *error);
    static const Vault *current();
    static void close(); // le coffre n'est plus utilisé (tests)

    // Clé dérivée pour un usage (historique, fichiers…)
    QByteArray key(const QByteArray &label) const;

    // Nom de clé de la configuration qui dirait avec qui l'on parle (adresse onion) : remplacé par 32 caractères
    // hexadécimaux tirés de la clé, toujours les mêmes pour ce nom
    QString hideName(const QString &name) const;

    // Valeur de la configuration, rangée sous le nom de clé name (complet, groupes compris) : chiffrée, ou relue
    QString sealValue(const QByteArray &plain, const QString &name) const;
    bool openValue(const QVariant &stored, QByteArray &plain, const QString &name) const;
    static bool isSealed(const QVariant &stored); // « sealed:v1: » ou « sealed:v2: »

private:
    explicit Vault(const QByteArray &master);
    void bindLegacyValues(QSettings &settings); // « sealed:v1: » rechiffrées sous leur nom

    QByteArray m_master, m_configKey, m_namesKey;
    bool m_acceptLegacy = false; // « sealed:v1: » encore relues (jusqu'à la fin de la migration)
};
