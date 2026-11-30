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
// « sealed:v1:<base64> », et l'historique (cf. history.h). La configuration garde :
//   vault/enabled  des secrets ont été chiffrés : sans la clé, rien n'est lisible
//   vault/check    une valeur connue, chiffrée : la clé du trousseau est bien celle de cette configuration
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

    // Valeur de la configuration : chiffrée, ou relue
    QString sealValue(const QByteArray &plain) const;
    bool openValue(const QVariant &stored, QByteArray &plain) const;
    static bool isSealed(const QVariant &stored);

private:
    explicit Vault(const QByteArray &master);
    QByteArray m_master, m_configKey, m_namesKey;
};
