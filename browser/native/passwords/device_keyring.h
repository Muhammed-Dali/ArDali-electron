#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QtGlobal>
#include <memory>

// OS Keyring / Device-bound secret service abstraction.
// On Linux desktop systems supporting the FreeDesktop Secret Service API
// (GNOME Keyring, KDE KWallet / ksecretd), this protects a per-vault
// 256-bit cryptographic device secret in the user's login session keyring.
// The device secret is bound with the user's master password to derive the
// vault key, ensuring offline attackers who steal the vault file cannot
// decrypt credentials without access to the device-bound secret.
class DeviceKeyring {
 public:
  class Provider {
   public:
    virtual ~Provider() = default;
    virtual bool isAvailable() const = 0;
    virtual bool storeSecret(const QString &vaultKeyId, const QByteArray &secret) = 0;
    virtual bool loadSecret(const QString &vaultKeyId, QByteArray *secret) = 0;
    virtual bool clearSecret(const QString &vaultKeyId) = 0;
    // A readable label ("DaliNira – Kişisel vault") and the owning profile's
    // tag (a hash of its data directory) stored as the item's "profile"
    // attribute. Providers without them store a plain item.
    virtual bool storeSecretWithContext(const QString &vaultKeyId, const QByteArray &secret,
                                        const QString &label, const QString &profileTag) {
      Q_UNUSED(label); Q_UNUSED(profileTag);
      return storeSecret(vaultKeyId, secret);
    }
    // vault_id of every item tagged with `profileTag`. false = unknown (no
    // keyring, locked collection, error): the caller must then delete nothing.
    // Never unlocks or prompts.
    virtual bool listProfileKeyIds(const QString &profileTag, QStringList *vaultKeyIds) {
      Q_UNUSED(profileTag); Q_UNUSED(vaultKeyIds);
      return false;
    }
    // Removes only the item of this vault id that carries this profile tag.
    virtual bool clearProfileSecret(const QString &vaultKeyId, const QString &profileTag) {
      Q_UNUSED(vaultKeyId); Q_UNUSED(profileTag);
      return false;
    }
  };

  static bool isAvailable();
  static bool storeSecret(const QString &vaultKeyId, const QByteArray &secret);
  static bool storeSecret(const QString &vaultKeyId, const QByteArray &secret,
                          const QString &label, const QString &profileTag);
  static bool loadSecret(const QString &vaultKeyId, QByteArray *secret);
  static bool clearSecret(const QString &vaultKeyId);
  static bool listProfileKeyIds(const QString &profileTag, QStringList *vaultKeyIds);
  static bool clearProfileSecret(const QString &vaultKeyId, const QString &profileTag);

  // True under scripts/isolated-test-run.py (DALINIRA_ISOLATED_TEST_RUN=1):
  // without a custom provider the keyring is then unavailable, so no test
  // ever writes to the user's real Secret Service.
  static bool isIsolatedTestRun();

  static void setCustomProviderForTesting(std::shared_ptr<Provider> provider);
  static void resetCustomProviderForTesting();
};
