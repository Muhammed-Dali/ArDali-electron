#pragma once

#include <QDateTime>
#include <QObject>
#include <QSet>
#include <QString>
#include <QUrl>
#include <QVector>
#include <QRecursiveMutex>

#include <chrono>
#include <functional>

class QTimer;

struct CredentialMetadata {
  QString id;
  QString origin;
  QString username;
  QDateTime createdAt;
  QDateTime updatedAt;
  // Compatibility-only field. Favicon bytes are resolved from the browser's
  // local favicon database and are never persisted in the credential vault.
  QString iconPngBase64;
  QString vaultId;
  QString vaultName;
  QString category;
};

struct CredentialSecret {
  QString origin;
  QString username;
  QString password;
  QString iconPngBase64;
  QString category;

  CredentialSecret() = default;
  CredentialSecret(const QString &o, const QString &u, const QString &p, const QString &icon = {}, const QString &cat = {})
      : origin(o), username(u), password(p), iconPngBase64(icon), category(cat) {}
  CredentialSecret(const CredentialSecret &) = default;
  CredentialSecret(CredentialSecret &&) noexcept = default;
  CredentialSecret &operator=(const CredentialSecret &) = default;
  CredentialSecret &operator=(CredentialSecret &&) noexcept = default;
  ~CredentialSecret() {
    wipe();
  }

  void wipe() {
    password.fill(QChar());
    password.clear();
    username.fill(QChar());
    username.clear();
    origin.fill(QChar());
    origin.clear();
    iconPngBase64.clear();
    category.clear();
  }
};

// Native-only encrypted credential store.  No web renderer is given a QObject,
// QWebChannel, or a callable API for this class.
class CredentialVault final : public QObject {
  Q_OBJECT
 public:
  explicit CredentialVault(const QString &dataDirectory, QObject *parent = nullptr, const QString &storageId = {});
  ~CredentialVault() override;

  static QString canonicalHttpsOrigin(const QUrl &url);
  static bool isStrongMasterPassword(const QString &password);
  static int cooldownForAttempt(int attempts);

  bool exists() const;
  bool isLocked() const;
  int autoLockTimeoutMs() const;
  bool setAutoLockTimeoutMs(int timeoutMs);
  QString lastError() const;
  bool create(const QString &masterPassword);
  bool unlock(const QString &masterPassword);
  void lock();
  bool save(const CredentialSecret &secret, bool *updated = nullptr);
  bool update(const QString &id, const CredentialSecret &secret);
  bool moveToCategory(const QString &id, const QString &category);
  bool changeMasterPassword(const QString &currentPassword, const QString &nextPassword);
  // Recovery key ("forgot master password"). The data key is wrapped a second
  // time with a random 160-bit recovery key (shown to the user once, as
  // XXXX-XXXX-... base32) bound to the same device secret as the master
  // password. Creating one needs an unlocked vault and replaces the old one;
  // resetting the master password with it keeps every record and unlocks.
  static QString normalizedRecoveryKey(const QString &input);
  // Keyring item label ("DaliNira – Kişisel vault") and owning profile tag
  // for device secrets stored from now on (CredentialVaultManager sets them).
  void setKeyringContext(const QString &label, const QString &profileTag);
  bool hasRecoveryKey() const;
  bool createRecoveryKey(QString *recoveryKey);
  bool resetMasterPasswordWithRecoveryKey(const QString &recoveryKey, const QString &nextPassword);
  bool remove(const QString &id);
  bool reset();
  QVector<CredentialMetadata> list() const;
  bool reveal(const QString &id, CredentialSecret *secret) const;
  QVector<CredentialMetadata> forOrigin(const QUrl &url) const;
  bool hasOrigin(const QString &origin) const;
  // Salted locked-vault origin hint for UI gating (never leaks plaintext
  // domains on disk; returns false for unsaved sites even while locked).
  bool hasOriginHint(const QString &origin) const;

  int schemaVersion() const;
  bool isDeviceBound() const;
  QString deviceBinding() const;
  QString storageId() const;
  QByteArray deviceSecret() const;
  bool importDeviceSecret(const QByteArray &secret);
  bool exportDeviceSecret(QByteArray *secret);
  QString canonicalKeyringId();

  bool isUnlockRateLimited() const;
  int remainingUnlockCooldownSeconds() const;
  int failedUnlockAttempts() const;
  void resetFailedUnlockAttempts();
  void setTimeProviderForTesting(std::function<qint64()> provider);

 signals:
  void lockStateChanged(bool locked);
  void changed();

 private:
  struct Record { QString id; qint64 createdAt = 0; qint64 updatedAt = 0; QByteArray encrypted; QByteArray nonce; QByteArray tag; };
  bool loadEnvelope();
  bool loadEnvelopeFromPath(const QString &candidate);
  bool persist();
  QByteArray collectionAuthenticator() const;
  bool validateDecryptedCollection() const;
  bool decryptRecord(const Record &record, CredentialSecret *secret) const;
  bool encryptRecord(Record *record, const CredentialSecret &secret);
  bool setError(const QString &error) const;
  void touch() const;
  void secureClear(QByteArray *value) const;

  void loadSecurityState();
  void persistSecurityState();
  void clearPersistedSecurityState();
  void recordFailedUnlockAttempt();
  qint64 nowEpochMs() const;

  QString originToken(const QString &canonicalOrigin) const;
  QString originHintToken(const QString &canonicalOrigin) const;
  void rebuildOriginIndexes();
  void loadOriginIndex();
  void persistOriginIndex();
  void clearPersistedOriginIndex();

  QString vaultKeyringId() const;
  QString legacyNosaltKeyringId() const;
  bool obtainDeviceSecret(QByteArray *outSecret) const;
  bool storeDeviceSecret(const QString &vaultKeyId, const QByteArray &secret) const;
  QString keyringLabel_;
  QString keyringProfile_;
  bool recoverLegacyDeviceSecret(const QString &masterPassword, QByteArray *outSecret);

  QString directory_;
  QString storageId_;
  QString path_;
  QString securityStatePath_;
  QString originIndexPath_;
  mutable QString lastError_;
  int schemaVersion_ = 3;
  QString deviceBinding_ = QStringLiteral("none");
  mutable QByteArray cachedDeviceSecret_;
  QByteArray salt_;
  QByteArray wrappedKey_;
  QByteArray wrappedNonce_;
  QByteArray wrappedTag_;
  QByteArray collectionTag_;
  QByteArray recoverySalt_;
  QByteArray recoveryWrappedKey_;
  QByteArray recoveryNonce_;
  QByteArray recoveryTag_;
  mutable QByteArray dataKey_;
  QVector<Record> records_;
  mutable QSet<QString> storedOriginHashes_;
  QByteArray originHintSalt_;
  mutable QSet<QString> storedOriginHintHashes_;
  mutable int failedUnlocks_ = 0;
  mutable qint64 cooldownExpiryEpochMs_ = 0;
  mutable std::chrono::steady_clock::time_point cooldownExpirySteady_{};
  mutable bool hasSteadyExpiry_ = false;
  std::function<qint64()> timeProvider_;
  mutable qint64 lastActivityMs_ = 0;
  mutable QRecursiveMutex mutex_;
  int autoLockTimeoutMs_ = 60 * 1000;
  QTimer *idleTimer_ = nullptr;
};
