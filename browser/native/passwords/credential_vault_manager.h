#pragma once

#include "credential_vault.h"

#include <QObject>
#include <QHash>
#include <QMutex>
#include <QStringList>
#include <QVector>

#include <functional>

struct VaultMetadata {
  QString id;
  QString name;
  bool locked = true;
};

// Native-only collection of independently encrypted credential vaults. Each
// entry owns a different CredentialVault instance, data key, and master
// password; a record id returned by this facade is namespaced by vault id.
class CredentialVaultManager final : public QObject {
  Q_OBJECT
 public:
  explicit CredentialVaultManager(const QString &dataDirectory, QObject *parent = nullptr);

  static QString canonicalHttpsOrigin(const QUrl &url) { return CredentialVault::canonicalHttpsOrigin(url); }
  static bool isStrongMasterPassword(const QString &password) { return CredentialVault::isStrongMasterPassword(password); }
  // Partially masked account identifier for UI lists (never the full email).
  static QString maskIdentity(const QString &value);

  QVector<VaultMetadata> vaults() const;
  QString activeVaultId() const;
  bool setActiveVault(const QString &id);
  bool exists() const;
  bool isLocked() const;
  bool isVaultLocked(const QString &id) const;
  bool isActiveVaultDeviceBound() const;
  bool authorizeSensitiveAction(const QString &vaultId, const QString &masterPassword);
  bool hasSensitiveAuthorization(const QString &vaultId) const;
  void clearSensitiveAuthorization(const QString &vaultId = {});
  // Length of the autofill/reveal re-authentication window: the vault's
  // auto-lock timeout, clamped to 30 s .. 3 min.
  qint64 sensitiveAuthorizationWindowMs(const QString &vaultId) const;
  QString lastError() const;
  int autoLockTimeoutMs() const;
  bool setAutoLockTimeoutMs(int timeoutMs);

  bool isUnlockRateLimited() const;
  bool isVaultUnlockRateLimited(const QString &vaultId) const;
  int remainingUnlockCooldownSeconds() const;
  int remainingVaultUnlockCooldownSeconds(const QString &vaultId) const;
  int failedUnlockAttempts() const;
  void resetFailedUnlockAttempts();
  void setTimeProviderForTesting(std::function<qint64()> provider);
  // Writes the pre-.dlvault JSON backup format; only tests use it.
  void setLegacyBackupFormatForTesting(bool on) { legacyBackupFormatForTesting_ = on; }

  bool create(const QString &masterPassword);
  bool createVault(const QString &name, const QString &masterPassword, QString *id = nullptr);
  bool unlock(const QString &masterPassword);
  bool unlockVault(const QString &id, const QString &masterPassword);
  QString owningVaultId(const QString &recordId) const;
  void lock();
  void lockVault(const QString &id);
  bool deleteVault(const QString &id);
  bool clearActiveVault();
  bool exportBackup(const QString &filePath, const QString &backupPassword) const;
  bool exportAuthorizedBackup(const QString &filePath, const QString &backupPassword) const;
  bool importBackup(const QString &filePath, const QString &backupPassword, QStringList *importedVaultNames = nullptr);

  bool save(const CredentialSecret &secret, bool *updated = nullptr);
  bool saveToVault(const QString &vaultId, const CredentialSecret &secret, bool *updated = nullptr);
  bool update(const QString &recordId, const CredentialSecret &secret);
  bool moveToCategory(const QString &recordId, const QString &category);
  QStringList categories(const QString &vaultId = {}) const;
  bool addCategory(const QString &name, const QString &vaultId = {});
  bool removeCategory(const QString &name, const QString &vaultId = {});
  bool changeMasterPassword(const QString &currentPassword, const QString &nextPassword);
  // Forgot master password: see CredentialVault. A vault without a recovery
  // key can only be deleted (deleteVault works while it is locked).
  bool hasRecoveryKey(const QString &vaultId) const;
  bool createRecoveryKey(const QString &vaultId, QString *recoveryKey);
  bool resetMasterPasswordWithRecoveryKey(const QString &vaultId, const QString &recoveryKey, const QString &nextPassword);
  bool remove(const QString &recordId);
  bool reset();
  QVector<CredentialMetadata> list() const;
  bool reveal(const QString &recordId, CredentialSecret *secret) const;
  QVector<CredentialMetadata> forOrigin(const QUrl &url) const;
  QVector<VaultMetadata> vaultsForOrigin(const QUrl &url) const;
  bool hasMatchingCredential(const QUrl &url) const;
  bool hasSavedOriginForUi(const QUrl &url) const;
  // Hash of this profile's data directory, stored as the keyring items'
  // "profile" attribute.
  QString keyringProfileTag() const { return profileTag_; }
  // Removes this profile's keyring items whose vault no longer exists (a vault
  // folder deleted by hand, an interrupted creation). Touches only items
  // tagged with this profile, only a well-formed vault id whose vault is
  // absent from a vault index that loaded cleanly, and only in an unlocked
  // keyring (never prompts). Returns the number removed, -1 when skipped.
  // Thread-safe against createVault/importBackup/deleteVault.
  int sweepOrphanedKeyringItems();

 signals:
  void lockStateChanged(bool locked);
  void changed();
  void vaultCreated(const QString &vaultId);

 private:
  struct Entry { QString id; QString name; CredentialVault *vault = nullptr; bool legacyStorage = false; };
  bool loadIndex();
  bool persistIndex();
  Entry *entry(const QString &id);
  const Entry *entry(const QString &id) const;
  Entry *activeEntry();
  const Entry *activeEntry() const;
  static QString namespacedId(const QString &vaultId, const QString &recordId);
  static bool splitId(const QString &id, QString *vaultId, QString *recordId);
  void attach(Entry *entry);
  bool setError(const QString &error) const;

  QString dataDirectory_;
  QString indexPath_;
  QVector<Entry> entries_;
  QString activeId_;
  mutable QString lastError_;
  std::function<qint64()> timeProvider_;
  bool legacyBackupFormatForTesting_ = false;
  QHash<QString, qint64> sensitiveAuthorizationExpiry_;
  void applyKeyringContext(Entry *candidate) const;
  QString profileTag_;
  bool indexHealthy_ = false;
  // Serializes the orphan sweep with every change of the vault list.
  QMutex vaultListMutex_;
};
