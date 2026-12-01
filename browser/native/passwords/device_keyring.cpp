#include "device_keyring.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QMutex>
#include <QMutexLocker>
#include <QtGlobal>

#include <cstring>

#if defined(DALINIRA_HAS_LIBSECRET)
#pragma push_macro("signals")
#pragma push_macro("slots")
#undef signals
#undef slots
#include <libsecret/secret.h>
#pragma pop_macro("slots")
#pragma pop_macro("signals")
#endif

namespace {
QMutex sMutex;
std::shared_ptr<DeviceKeyring::Provider> sCustomProvider;

#if defined(DALINIRA_HAS_LIBSECRET)
const SecretSchema *daliniraVaultSchema() {
  static const SecretSchema schema = {
    "org.dalinira.Browser.VaultDeviceSecret",
    SECRET_SCHEMA_NONE,
    {
      { "application", SECRET_SCHEMA_ATTRIBUTE_STRING },
      { "vault_id", SECRET_SCHEMA_ATTRIBUTE_STRING },
      { "profile", SECRET_SCHEMA_ATTRIBUTE_STRING },
      { nullptr, static_cast<SecretSchemaAttributeType>(0) },
    },
    0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr
  };
  return &schema;
}
#endif

class DefaultProvider final : public DeviceKeyring::Provider {
 public:
  bool isAvailable() const override {
#if defined(DALINIRA_HAS_LIBSECRET)
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) {
      return false;
    }
    auto *iface = bus.interface();
    if (!iface || !iface->isServiceRegistered(QStringLiteral("org.freedesktop.secrets"))) {
      return false;
    }
    return true;
#else
    return false;
#endif
  }

  bool storeSecret(const QString &vaultKeyId, const QByteArray &secret) override {
    return storeSecretWithContext(vaultKeyId, secret, {}, {});
  }

  bool storeSecretWithContext(const QString &vaultKeyId, const QByteArray &secret,
                              const QString &label, const QString &profileTag) override {
#if defined(DALINIRA_HAS_LIBSECRET)
    if (!isAvailable() || vaultKeyId.isEmpty() || secret.isEmpty()) {
      return false;
    }
    QByteArray b64 = secret.toBase64();
    const QByteArray id = vaultKeyId.toUtf8();
    const QByteArray tag = profileTag.toUtf8();
    const QByteArray name = label.isEmpty() ? QByteArrayLiteral("DaliNira Browser Vault Key") : label.toUtf8();
    GHashTable *attributes = g_hash_table_new(g_str_hash, g_str_equal);
    g_hash_table_insert(attributes, const_cast<char *>("application"), const_cast<char *>("dalinira-browser"));
    g_hash_table_insert(attributes, const_cast<char *>("vault_id"), const_cast<char *>(id.constData()));
    if (!tag.isEmpty()) g_hash_table_insert(attributes, const_cast<char *>("profile"), const_cast<char *>(tag.constData()));
    GError *error = nullptr;
    const gboolean res = secret_password_storev_sync(daliniraVaultSchema(), attributes, SECRET_COLLECTION_DEFAULT,
                                                     name.constData(), b64.constData(), nullptr, &error);
    g_hash_table_unref(attributes);
    std::fill(b64.begin(), b64.end(), '\0');
    if (error) {
      g_error_free(error);
      return false;
    }
    return (res == TRUE);
#else
    Q_UNUSED(vaultKeyId);
    Q_UNUSED(secret);
    Q_UNUSED(label);
    Q_UNUSED(profileTag);
    return false;
#endif
  }

  bool listProfileKeyIds(const QString &profileTag, QStringList *vaultKeyIds) override {
#if defined(DALINIRA_HAS_LIBSECRET)
    if (!vaultKeyIds || profileTag.isEmpty() || !isAvailable()) return false;
    vaultKeyIds->clear();
    GError *error = nullptr;
    // Only an unlocked default collection: listing and deleting then never
    // raise an unlock prompt at browser start.
    SecretService *service = secret_service_get_sync(SECRET_SERVICE_NONE, nullptr, &error);
    if (error) { g_error_free(error); return false; }
    if (!service) return false;
    SecretCollection *collection = secret_collection_for_alias_sync(service, SECRET_COLLECTION_DEFAULT,
                                                                    SECRET_COLLECTION_NONE, nullptr, &error);
    g_object_unref(service);
    if (error) { g_error_free(error); if (collection) g_object_unref(collection); return false; }
    if (!collection) return false;
    const bool locked = secret_collection_get_locked(collection);
    g_object_unref(collection);
    if (locked) return false;
    const QByteArray tag = profileTag.toUtf8();
    GList *items = secret_password_search_sync(daliniraVaultSchema(), SECRET_SEARCH_ALL, nullptr, &error,
                                               "application", "dalinira-browser",
                                               "profile", tag.constData(), nullptr);
    if (error) { g_error_free(error); g_list_free_full(items, g_object_unref); return false; }
    for (GList *node = items; node; node = node->next) {
      GHashTable *attributes = secret_retrievable_get_attributes(SECRET_RETRIEVABLE(node->data));
      if (!attributes) continue;
      const auto *id = static_cast<const char *>(g_hash_table_lookup(attributes, "vault_id"));
      const auto *owner = static_cast<const char *>(g_hash_table_lookup(attributes, "profile"));
      if (id && owner && tag == owner) vaultKeyIds->append(QString::fromUtf8(id));
      g_hash_table_unref(attributes);
    }
    g_list_free_full(items, g_object_unref);
    return true;
#else
    Q_UNUSED(profileTag);
    Q_UNUSED(vaultKeyIds);
    return false;
#endif
  }

  bool clearProfileSecret(const QString &vaultKeyId, const QString &profileTag) override {
#if defined(DALINIRA_HAS_LIBSECRET)
    if (vaultKeyId.isEmpty() || profileTag.isEmpty() || !isAvailable()) return false;
    GError *error = nullptr;
    const gboolean res = secret_password_clear_sync(daliniraVaultSchema(), nullptr, &error,
                                                    "application", "dalinira-browser",
                                                    "vault_id", vaultKeyId.toUtf8().constData(),
                                                    "profile", profileTag.toUtf8().constData(), nullptr);
    if (error) { g_error_free(error); return false; }
    return res == TRUE;
#else
    Q_UNUSED(vaultKeyId);
    Q_UNUSED(profileTag);
    return false;
#endif
  }

  bool loadSecret(const QString &vaultKeyId, QByteArray *secret) override {
#if defined(DALINIRA_HAS_LIBSECRET)
    if (!secret || !isAvailable() || vaultKeyId.isEmpty()) {
      return false;
    }
    GError *error = nullptr;
    gchar *raw = secret_password_lookup_sync(
        daliniraVaultSchema(),
        nullptr,
        &error,
        "application", "dalinira-browser",
        "vault_id", vaultKeyId.toUtf8().constData(),
        nullptr);
    if (error) {
      g_error_free(error);
      return false;
    }
    if (!raw) {
      return false;
    }
    const QByteArray b64(raw);
    std::memset(raw, 0, std::strlen(raw));
    secret_password_free(raw);
    *secret = QByteArray::fromBase64(b64);
    return !secret->isEmpty();
#else
    Q_UNUSED(vaultKeyId);
    Q_UNUSED(secret);
    return false;
#endif
  }

  bool clearSecret(const QString &vaultKeyId) override {
#if defined(DALINIRA_HAS_LIBSECRET)
    if (!isAvailable() || vaultKeyId.isEmpty()) {
      return false;
    }
    GError *error = nullptr;
    const gboolean res = secret_password_clear_sync(
        daliniraVaultSchema(),
        nullptr,
        &error,
        "application", "dalinira-browser",
        "vault_id", vaultKeyId.toUtf8().constData(),
        nullptr);
    if (error) {
      g_error_free(error);
      return false;
    }
    return (res == TRUE);
#else
    Q_UNUSED(vaultKeyId);
    return false;
#endif
  }
};

// Tests never reach the user's real Secret Service. scripts/isolated-test-run.py
// (every CTest test and the GUI tier) exports DALINIRA_ISOLATED_TEST_RUN=1 but
// keeps the session bus reachable; a test vault created in a temporary
// directory would leave an orphaned "DaliNira Browser Vault Key" behind
// (9160 accumulated by 2026-11-22). Tests that need a keyring install a
// provider with setCustomProviderForTesting().
class TestRunWithoutKeyring final : public DeviceKeyring::Provider {
 public:
  bool isAvailable() const override { return false; }
  bool storeSecret(const QString &, const QByteArray &) override { return false; }
  bool loadSecret(const QString &, QByteArray *) override { return false; }
  bool clearSecret(const QString &) override { return false; }
};

DeviceKeyring::Provider *effectiveProvider() {
  if (sCustomProvider) {
    return sCustomProvider.get();
  }
  if (DeviceKeyring::isIsolatedTestRun()) {
    static TestRunWithoutKeyring testRunProv;
    return &testRunProv;
  }
  static DefaultProvider defaultProv;
  return &defaultProv;
}

}  // namespace

bool DeviceKeyring::isIsolatedTestRun() {
  static const bool isolated = qgetenv("DALINIRA_ISOLATED_TEST_RUN") == "1";
  return isolated;
}

bool DeviceKeyring::isAvailable() {
  QMutexLocker locker(&sMutex);
  return effectiveProvider()->isAvailable();
}

bool DeviceKeyring::storeSecret(const QString &vaultKeyId, const QByteArray &secret) {
  QMutexLocker locker(&sMutex);
  return effectiveProvider()->storeSecret(vaultKeyId, secret);
}

bool DeviceKeyring::storeSecret(const QString &vaultKeyId, const QByteArray &secret,
                                const QString &label, const QString &profileTag) {
  QMutexLocker locker(&sMutex);
  return effectiveProvider()->storeSecretWithContext(vaultKeyId, secret, label, profileTag);
}

bool DeviceKeyring::listProfileKeyIds(const QString &profileTag, QStringList *vaultKeyIds) {
  QMutexLocker locker(&sMutex);
  return effectiveProvider()->listProfileKeyIds(profileTag, vaultKeyIds);
}

bool DeviceKeyring::clearProfileSecret(const QString &vaultKeyId, const QString &profileTag) {
  QMutexLocker locker(&sMutex);
  return effectiveProvider()->clearProfileSecret(vaultKeyId, profileTag);
}

bool DeviceKeyring::loadSecret(const QString &vaultKeyId, QByteArray *secret) {
  QMutexLocker locker(&sMutex);
  return effectiveProvider()->loadSecret(vaultKeyId, secret);
}

bool DeviceKeyring::clearSecret(const QString &vaultKeyId) {
  QMutexLocker locker(&sMutex);
  return effectiveProvider()->clearSecret(vaultKeyId);
}

void DeviceKeyring::setCustomProviderForTesting(std::shared_ptr<Provider> provider) {
  QMutexLocker locker(&sMutex);
  sCustomProvider = std::move(provider);
}

void DeviceKeyring::resetCustomProviderForTesting() {
  QMutexLocker locker(&sMutex);
  sCustomProvider.reset();
}
