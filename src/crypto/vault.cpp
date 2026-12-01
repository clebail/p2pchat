#include "vault.h"

#include "crypto.h"
#include "keystore.h"

#include <QSettings>

#include <memory>

namespace {

const QString LegacyPrefix = QStringLiteral("sealed:v1:"); // sans lien au nom de clé
const QString SealedPrefix = QStringLiteral("sealed:v2:");
const QByteArray NameContext = QByteArrayLiteral("p2pchat-config-v2");
const QByteArray CheckValue = QByteArrayLiteral("p2pchat-vault");
constexpr int KeySize = 32;

std::unique_ptr<Vault> &instance()
{
    static std::unique_ptr<Vault> v;
    return v;
}

} // namespace

Vault::Vault(const QByteArray &master)
    : m_master(master), m_configKey(Crypto::deriveKey(master, "config")), m_namesKey(Crypto::deriveKey(master, "names"))
{
}

const Vault *Vault::current()
{
    return instance().get();
}

void Vault::close()
{
    instance().reset();
}

Vault::Status Vault::open(QSettings &settings, KeyStore *store, const std::function<void(QSettings &)> &seal,
                          QString *error)
{
    close();
    const bool enabled = settings.value("vault/enabled").toBool();
    QString storeError;
    QByteArray master;
    KeyStore::Status st = store ? store->load(master, &storeError) : KeyStore::Unavailable;
    if (!store)
        storeError = tr("P2P Chat a été compilé sans trousseau");

    if (st == KeyStore::Ok && master.size() != KeySize) {
        st = KeyStore::Failed;
        storeError = tr("la clé du trousseau est abîmée");
    }
    if (st != KeyStore::Ok && enabled) {
        if (error)
            *error = st == KeyStore::NotFound ? tr("la clé de P2P Chat n'est plus dans le trousseau") : storeError;
        return Locked;
    }
    if (st == KeyStore::Unavailable || st == KeyStore::Failed) {
        // Rien n'est encore chiffré : on reste en clair, et on réessaiera au prochain lancement
        if (error)
            *error = storeError;
        return Unavailable;
    }

    if (st == KeyStore::NotFound) {
        // Premier lancement avec un trousseau : nouvelle clé, relue pour s'assurer qu'elle est bien gardée
        master = Crypto::randomBytes(KeySize);
        QByteArray reread;
        if (master.size() != KeySize || store->save(master, &storeError) != KeyStore::Ok
            || store->load(reread, &storeError) != KeyStore::Ok || reread != master) {
            if (error)
                *error = storeError.isEmpty() ? tr("le trousseau n'a pas gardé la clé") : storeError;
            return Unavailable;
        }
    }

    std::unique_ptr<Vault> vault(new Vault(master));
    vault->m_acceptLegacy = !settings.value("vault/bound").toBool();
    if (enabled) {
        QByteArray check;
        if (!vault->openValue(settings.value("vault/check"), check, "vault/check") || check != CheckValue) {
            if (error)
                *error = tr("la clé du trousseau n'est pas celle de cette configuration");
            return Locked;
        }
    } else {
        settings.setValue("vault/check", vault->sealValue(CheckValue, "vault/check"));
        settings.setValue("vault/enabled", true);
    }
    if (vault->m_acceptLegacy)
        vault->bindLegacyValues(settings);
    instance() = std::move(vault);
    if (seal)
        seal(settings); // secrets encore en clair : migration, ou valeurs écrites sans coffre
    settings.sync();
    return Ready;
}

void Vault::bindLegacyValues(QSettings &settings)
{
    // Rechiffrées sous leur propre nom : une valeur déplacée avant cette migration ne peut plus être détectée,
    // mais aucune ne pourra l'être ensuite. Illisible (abîmée) : laissée telle quelle, elle restera refusée.
    for (const QString &name : settings.allKeys()) {
        const QVariant v = settings.value(name);
        QByteArray plain;
        if (isSealed(v) && v.toString().startsWith(LegacyPrefix) && openValue(v, plain, name))
            settings.setValue(name, sealValue(plain, name));
    }
    settings.setValue("vault/bound", true);
    m_acceptLegacy = false;
}

QByteArray Vault::key(const QByteArray &label) const
{
    return Crypto::deriveKey(m_master, label);
}

QString Vault::hideName(const QString &name) const
{
    return QString::fromLatin1(Crypto::deriveKey(m_namesKey, name.toUtf8(), 16).toHex());
}

QString Vault::sealValue(const QByteArray &plain, const QString &name) const
{
    return SealedPrefix
           + QString::fromLatin1(Crypto::seal(m_configKey, plain, NameContext + '\0' + name.toUtf8()).toBase64());
}

bool Vault::isSealed(const QVariant &stored)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const bool isString = stored.typeId() == QMetaType::QString;
#else
    const bool isString = stored.type() == QVariant::String;
#endif
    return isString && (stored.toString().startsWith(SealedPrefix) || stored.toString().startsWith(LegacyPrefix));
}

bool Vault::openValue(const QVariant &stored, QByteArray &plain, const QString &name) const
{
    if (!isSealed(stored))
        return false;
    const QString text = stored.toString();
    if (text.startsWith(LegacyPrefix)) {
        if (!m_acceptLegacy)
            return false; // migration faite : une valeur d'avant ne peut venir que d'une ancienne copie
        return Crypto::open(m_configKey, QByteArray::fromBase64(text.mid(LegacyPrefix.size()).toLatin1()), plain);
    }
    const QByteArray sealed = QByteArray::fromBase64(text.mid(SealedPrefix.size()).toLatin1());
    return Crypto::open(m_configKey, sealed, plain, NameContext + '\0' + name.toUtf8());
}
