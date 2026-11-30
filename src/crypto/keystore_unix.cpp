// Trousseau, Linux (et autres Unix) : Secret Service par libsecret (GNOME Keyring, KWallet…)
//
// glib nomme « signals » des champs de structures : ses en-têtes passent avant ceux de Qt, qui en font une macro
#ifdef P2P_KEYSTORE_LIBSECRET
#  include <libsecret/secret.h>
#endif

#include "keystore.h"

namespace {

#ifdef P2P_KEYSTORE_LIBSECRET

const SecretSchema *schema()
{
    static const SecretSchema s = {"org.p2pchat.MasterKey",
                                   SECRET_SCHEMA_NONE,
                                   {{"config", SECRET_SCHEMA_ATTRIBUTE_STRING}, {nullptr, SECRET_SCHEMA_ATTRIBUTE_STRING}},
                                   0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    return &s;
}

// Pas de Secret Service sur le bus de session (bureau minimal, session sans D-Bus…) : indisponible ;
// le reste (trousseau verrouillé, déverrouillage annulé…) : refus
KeyStore::Status fromError(GError *err, QString *error)
{
    if (error)
        *error = QString::fromUtf8(err->message);
    const bool absent = err->domain == G_DBUS_ERROR || err->domain == G_IO_ERROR;
    g_error_free(err);
    return absent ? KeyStore::Unavailable : KeyStore::Failed;
}

class SecretServiceStore : public KeyStore
{
public:
    explicit SecretServiceStore(const QString &settingsFile) : m_config(settingsFile.toUtf8()) {}

    Status load(QByteArray &key, QString *error) override
    {
        GError *err = nullptr;
        gchar *value = secret_password_lookup_sync(schema(), nullptr, &err, "config", m_config.constData(), nullptr);
        if (err)
            return fromError(err, error);
        if (!value)
            return NotFound;
        key = QByteArray::fromBase64(QByteArray(value));
        secret_password_free(value);
        return Ok;
    }

    Status save(const QByteArray &key, QString *error) override
    {
        GError *err = nullptr;
        secret_password_store_sync(schema(), SECRET_COLLECTION_DEFAULT, "P2P Chat", key.toBase64().constData(),
                                   nullptr, &err, "config", m_config.constData(), nullptr);
        return err ? fromError(err, error) : Ok;
    }

private:
    QByteArray m_config;
};

#endif

} // namespace

std::unique_ptr<KeyStore> KeyStore::system(const QString &settingsFile)
{
#ifdef P2P_KEYSTORE_LIBSECRET
    return std::make_unique<SecretServiceStore>(settingsFile);
#else
    Q_UNUSED(settingsFile)
    return nullptr; // compilé sans libsecret : pas de trousseau
#endif
}
