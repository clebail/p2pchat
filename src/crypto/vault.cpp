#include "vault.h"

#include "crypto.h"
#include "keystore.h"

#include <QSettings>

#include <memory>

namespace {

const QString SealedPrefix = QStringLiteral("sealed:v1:");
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
    if (enabled) {
        QByteArray check;
        if (!vault->openValue(settings.value("vault/check"), check) || check != CheckValue) {
            if (error)
                *error = tr("la clé du trousseau n'est pas celle de cette configuration");
            return Locked;
        }
    } else {
        settings.setValue("vault/check", vault->sealValue(CheckValue));
        settings.setValue("vault/enabled", true);
    }
    instance() = std::move(vault);
    if (seal)
        seal(settings); // secrets encore en clair : migration, ou valeurs écrites sans coffre
    settings.sync();
    return Ready;
}

QByteArray Vault::key(const QByteArray &label) const
{
    return Crypto::deriveKey(m_master, label);
}

QString Vault::hideName(const QString &name) const
{
    return QString::fromLatin1(Crypto::deriveKey(m_namesKey, name.toUtf8(), 16).toHex());
}

QString Vault::sealValue(const QByteArray &plain) const
{
    return SealedPrefix + QString::fromLatin1(Crypto::seal(m_configKey, plain).toBase64());
}

bool Vault::isSealed(const QVariant &stored)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const bool isString = stored.typeId() == QMetaType::QString;
#else
    const bool isString = stored.type() == QVariant::String;
#endif
    return isString && stored.toString().startsWith(SealedPrefix);
}

bool Vault::openValue(const QVariant &stored, QByteArray &plain) const
{
    if (!isSealed(stored))
        return false;
    const QByteArray sealed = QByteArray::fromBase64(stored.toString().mid(SealedPrefix.size()).toLatin1());
    return Crypto::open(m_configKey, sealed, plain);
}
