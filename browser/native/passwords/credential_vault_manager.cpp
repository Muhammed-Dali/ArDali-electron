#include "credential_vault_manager.h"

#include <QDir>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCryptographicHash>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>

#include <openssl/evp.h>
#include <openssl/rand.h>
#include "device_keyring.h"
#include "i18n/i18n.h"

namespace {
constexpr int kMaxVaults = 32;
constexpr int kMaxVaultNameLength = 64;
constexpr int kBackupIterations = 600000;
constexpr int kBackupKeyBytes = 32;
constexpr int kBackupNonceBytes = 12;
constexpr int kBackupTagBytes = 16;
constexpr qint64 kMaxBackupBytes = 64 * 1024 * 1024;
// The re-authentication window for autofill/reveal follows the vault's
// auto-lock timeout (30 s .. 3 min), so "unlock and fill" never asks again
// sooner than the vault itself would lock.
constexpr qint64 kMinSensitiveAuthorizationMs = 30 * 1000;
constexpr qint64 kMaxSensitiveAuthorizationMs = 3 * 60 * 1000;
QString normalizedName(const QString &name) { return name.simplified().left(kMaxVaultNameLength); }
QByteArray encoded(const QByteArray &value) { return value.toBase64(); }
QByteArray decoded(const QJsonValue &value) { return QByteArray::fromBase64(value.toString().toLatin1()); }
bool randomBytes(QByteArray *out, int size) { out->resize(size); return RAND_bytes(reinterpret_cast<unsigned char *>(out->data()), size) == 1; }
bool backupKey(const QString &password, const QByteArray &salt, QByteArray *key) { const QByteArray value = password.toUtf8(); key->resize(kBackupKeyBytes); return PKCS5_PBKDF2_HMAC(value.constData(), value.size(), reinterpret_cast<const unsigned char *>(salt.constData()), salt.size(), kBackupIterations, EVP_sha256(), kBackupKeyBytes, reinterpret_cast<unsigned char *>(key->data())) == 1; }
void wipe(QByteArray *value) { if (!value) return; std::fill(value->begin(), value->end(), '\0'); value->clear(); }
bool backupCipher(bool encrypt, const QByteArray &key, const QByteArray &nonce, const QByteArray &input, QByteArray *output, QByteArray *tag, const QByteArray &aad = {}) {
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new(); if (!ctx) return false; int size = 0, finalSize = 0; bool ok = false; output->resize(input.size() + kBackupTagBytes);
  do { if (EVP_CipherInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr, encrypt ? 1 : 0) != 1) break; if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, nonce.size(), nullptr) != 1) break; if (EVP_CipherInit_ex(ctx, nullptr, nullptr, reinterpret_cast<const unsigned char *>(key.constData()), reinterpret_cast<const unsigned char *>(nonce.constData()), -1) != 1) break;
    // The .dlvault header is authenticated as AAD: any modified header byte fails the tag.
    if (!aad.isEmpty()) { int aadSize = 0; if (EVP_CipherUpdate(ctx, nullptr, &aadSize, reinterpret_cast<const unsigned char *>(aad.constData()), aad.size()) != 1) break; }
    if (EVP_CipherUpdate(ctx, reinterpret_cast<unsigned char *>(output->data()), &size, reinterpret_cast<const unsigned char *>(input.constData()), input.size()) != 1) break;
    if (!encrypt && (tag->size() != kBackupTagBytes || EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, kBackupTagBytes, tag->data()) != 1)) break;
    if (EVP_CipherFinal_ex(ctx, reinterpret_cast<unsigned char *>(output->data()) + size, &finalSize) != 1) break;
    output->resize(size + finalSize);
    if (encrypt) { tag->resize(kBackupTagBytes); if (EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, kBackupTagBytes, tag->data()) != 1) break; }
    ok = true;
  } while (false);
  EVP_CIPHER_CTX_free(ctx); return ok;
}
// ---- .dlvault (DaliNira vault backup, format 2) --------------------------------
// Binary, no readable text. Layout (big endian):
//   magic[12] | u16 version=2 | u8 kdf=1 (scrypt) | u8 log2N | u8 r | u8 p |
//   salt[32] | nonce[12] | u32 ciphertextLength | ciphertext | tag[16]
// Everything before the ciphertext is the AES-256-GCM AAD. The plaintext is
// u32 jsonLength | json | zero padding to a 4 KiB multiple, so the file size
// does not reveal how many vaults or records it holds. Only DaliNira's own
// KDF parameters are accepted, so a crafted file cannot force a huge scrypt.
constexpr char kDlVaultMagic[12] = {'\x89', 'D', 'L', 'V', 'A', 'U', 'L', 'T', '\r', '\n', '\x1a', '\n'};
constexpr quint16 kDlVaultVersion = 2;
constexpr quint8 kDlVaultKdfScrypt = 1;
constexpr quint8 kDlVaultLog2N = 17;  // N = 131072, r = 8 -> 128 MiB
constexpr quint8 kDlVaultR = 8;
constexpr quint8 kDlVaultP = 1;
constexpr int kDlVaultSaltBytes = 32;
constexpr int kDlVaultHeaderBytes = 12 + 2 + 4 + kDlVaultSaltBytes + kBackupNonceBytes + 4;
constexpr int kDlVaultPadBlock = 4096;
bool scryptBackupKey(const QString &password, const QByteArray &salt, QByteArray *key) {
  QByteArray value = password.toUtf8(); key->resize(kBackupKeyBytes);
  const bool ok = EVP_PBE_scrypt(value.constData(), size_t(value.size()), reinterpret_cast<const unsigned char *>(salt.constData()), size_t(salt.size()),
                                 uint64_t(1) << kDlVaultLog2N, kDlVaultR, kDlVaultP, uint64_t(256) * 1024 * 1024,
                                 reinterpret_cast<unsigned char *>(key->data()), size_t(key->size())) == 1;
  wipe(&value); if (!ok) wipe(key); return ok;
}
void putU16(QByteArray *out, quint16 v) { out->append(char(v >> 8)); out->append(char(v & 0xff)); }
void putU32(QByteArray *out, quint32 v) { for (int s = 24; s >= 0; s -= 8) out->append(char((v >> s) & 0xff)); }
quint32 getU32(const QByteArray &in, int at) { quint32 v = 0; for (int i = 0; i < 4; ++i) v = (v << 8) | quint8(in.at(at + i)); return v; }
QByteArray dlVaultHeader(const QByteArray &salt, const QByteArray &nonce, quint32 ciphertextLength) {
  QByteArray h(kDlVaultMagic, sizeof(kDlVaultMagic)); putU16(&h, kDlVaultVersion);
  h.append(char(kDlVaultKdfScrypt)); h.append(char(kDlVaultLog2N)); h.append(char(kDlVaultR)); h.append(char(kDlVaultP));
  h.append(salt); h.append(nonce); putU32(&h, ciphertextLength); return h;
}
bool isDlVault(const QByteArray &bytes) { return bytes.startsWith(QByteArray(kDlVaultMagic, sizeof(kDlVaultMagic))); }
// Returns the decrypted JSON payload of a .dlvault file, or an empty array.
QByteArray openDlVault(const QByteArray &bytes, const QString &password, bool *wellFormed) {
  *wellFormed = false;
  if (bytes.size() < kDlVaultHeaderBytes + kBackupTagBytes || !isDlVault(bytes)) return {};
  const QByteArray expectedPrefix = dlVaultHeader(QByteArray(kDlVaultSaltBytes, '\0'), QByteArray(kBackupNonceBytes, '\0'), 0).left(18);
  if (bytes.left(18) != expectedPrefix) return {};  // version or KDF parameters differ
  const quint32 ctLen = getU32(bytes, kDlVaultHeaderBytes - 4);
  if (ctLen == 0 || qint64(ctLen) > kMaxBackupBytes || qint64(kDlVaultHeaderBytes) + ctLen + kBackupTagBytes != bytes.size()) return {};
  *wellFormed = true;
  const QByteArray header = bytes.left(kDlVaultHeaderBytes);
  const QByteArray salt = bytes.mid(18, kDlVaultSaltBytes), nonce = bytes.mid(18 + kDlVaultSaltBytes, kBackupNonceBytes);
  QByteArray ciphertext = bytes.mid(kDlVaultHeaderBytes, int(ctLen)), tag = bytes.right(kBackupTagBytes), key, plain;
  const bool ok = scryptBackupKey(password, salt, &key) && backupCipher(false, key, nonce, ciphertext, &plain, &tag, header);
  wipe(&key); wipe(&ciphertext);
  if (!ok || plain.size() < 4) { wipe(&plain); return {}; }
  const quint32 jsonLen = getU32(plain, 0);
  if (jsonLen == 0 || qint64(jsonLen) > plain.size() - 4) { wipe(&plain); return {}; }
  QByteArray json = plain.mid(4, int(jsonLen)); wipe(&plain); return json;
}
bool validEnvelope(const QByteArray &bytes) { const QJsonObject root = QJsonDocument::fromJson(bytes).object(); const int ver = root.value(QStringLiteral("schemaVersion")).toInt(); return (ver == 2 || ver == 3 || ver == 4) && root.value(QStringLiteral("kdf")).toString() == QLatin1String("PBKDF2-HMAC-SHA256") && root.value(QStringLiteral("records")).isArray(); }
}

CredentialVaultManager::CredentialVaultManager(const QString &dataDirectory, QObject *parent)
    : QObject(parent), dataDirectory_(dataDirectory), indexPath_(dataDirectory + QStringLiteral("/credential-vault/vault-index.json")) {
  profileTag_ = QString::fromLatin1(QCryptographicHash::hash(
      QByteArrayLiteral("dalinira-keyring-profile-v1:") + QFileInfo(dataDirectory).absoluteFilePath().toUtf8(),
      QCryptographicHash::Sha256).toHex().left(32));
  indexHealthy_ = loadIndex();
}

void CredentialVaultManager::applyKeyringContext(Entry *candidate) const {
  if (candidate && candidate->vault)
    candidate->vault->setKeyringContext(I18n::text(QStringLiteral("passwords.keyring_label")).arg(candidate->name), profileTag_);
}

bool CredentialVaultManager::setError(const QString &error) const { lastError_ = error; return false; }
CredentialVaultManager::Entry *CredentialVaultManager::entry(const QString &id) { for (Entry &candidate : entries_) if (candidate.id == id) return &candidate; return nullptr; }
const CredentialVaultManager::Entry *CredentialVaultManager::entry(const QString &id) const { for (const Entry &candidate : entries_) if (candidate.id == id) return &candidate; return nullptr; }
CredentialVaultManager::Entry *CredentialVaultManager::activeEntry() { return entry(activeId_); }
const CredentialVaultManager::Entry *CredentialVaultManager::activeEntry() const { return entry(activeId_); }
QString CredentialVaultManager::namespacedId(const QString &vaultId, const QString &recordId) { return vaultId + QLatin1Char(':') + recordId; }
bool CredentialVaultManager::splitId(const QString &id, QString *vaultId, QString *recordId) { const int colon = id.indexOf(QLatin1Char(':')); if (colon <= 0 || colon == id.size() - 1) return false; if (vaultId) *vaultId = id.left(colon); if (recordId) *recordId = id.mid(colon + 1); return true; }

void CredentialVaultManager::attach(Entry *candidate) {
  if (!candidate || !candidate->vault) return;
  connect(candidate->vault, &CredentialVault::changed, this, [this] { emit changed(); });
  const QString vaultId = candidate->id;
  connect(candidate->vault, &CredentialVault::lockStateChanged, this, [this, vaultId](bool locked) {
    if (locked) clearSensitiveAuthorization(vaultId);
    emit lockStateChanged(isLocked());
    emit changed();
  });
}

bool CredentialVaultManager::loadIndex() {
  entries_.clear(); activeId_.clear();
  const auto add = [this](const QString &id, const QString &name, bool legacy) {
    if (id.isEmpty() || name.isEmpty() || entries_.size() >= kMaxVaults) return false;
    auto *vault = new CredentialVault(dataDirectory_, this, legacy ? QString{} : id);
    if (timeProvider_) vault->setTimeProviderForTesting(timeProvider_);
    entries_.append({id, name, vault, legacy}); attach(&entries_.last()); applyKeyringContext(&entries_.last()); return true;
  };
  QFile file(indexPath_);
  if (file.exists()) {
    if (!file.open(QIODevice::ReadOnly)) return setError(QStringLiteral("vault-index-read-failed"));
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    if (root.value(QStringLiteral("schemaVersion")).toInt() != 1) return setError(QStringLiteral("invalid-vault-index"));
    for (const QJsonValue &value : root.value(QStringLiteral("vaults")).toArray()) {
      const QJsonObject object = value.toObject(); const QString id = object.value(QStringLiteral("id")).toString(); const QString name = normalizedName(object.value(QStringLiteral("name")).toString()); const bool legacy = object.value(QStringLiteral("legacyStorage")).toBool(false);
      if (!id.contains(QRegularExpression(QStringLiteral("^[a-f0-9-]{36}$"))) || name.isEmpty() || !add(id, name, legacy)) return setError(QStringLiteral("invalid-vault-index"));
    }
    activeId_ = root.value(QStringLiteral("activeVaultId")).toString();
    if (!activeEntry() && !entries_.isEmpty()) activeId_ = entries_.front().id;
    return true;
  }
  // Non-destructive migration: the pre-multi-vault file becomes Kişisel.
  if (QFileInfo::exists(dataDirectory_ + QStringLiteral("/credential-vault/vault-v2.json"))) {
    const QString legacyId = QStringLiteral("00000000-0000-0000-0000-000000000001");
    if (!add(legacyId, I18n::text(QStringLiteral("passwords.default_vault_name")), true)) return false;
    activeId_ = legacyId;
    return persistIndex();
  }
  return true;
}

bool CredentialVaultManager::persistIndex() {
  const QString directory = QFileInfo(indexPath_).absolutePath(); QDir().mkpath(directory); QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
  QJsonArray vaults;
  for (const Entry &candidate : entries_) vaults.append(QJsonObject{{QStringLiteral("id"), candidate.id}, {QStringLiteral("name"), candidate.name}, {QStringLiteral("legacyStorage"), candidate.legacyStorage}});
  QSaveFile file(indexPath_); const QByteArray bytes = QJsonDocument(QJsonObject{{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("activeVaultId"), activeId_}, {QStringLiteral("vaults"), vaults}}).toJson(QJsonDocument::Compact);
  if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) || file.write(bytes) != bytes.size() || !file.commit()) return setError(QStringLiteral("vault-index-write-failed"));
  QFile::setPermissions(indexPath_, QFileDevice::ReadOwner | QFileDevice::WriteOwner); return true;
}

QVector<VaultMetadata> CredentialVaultManager::vaults() const { QVector<VaultMetadata> result; result.reserve(entries_.size()); for (const Entry &candidate : entries_) result.append({candidate.id, candidate.name, candidate.vault->isLocked()}); return result; }
QString CredentialVaultManager::activeVaultId() const { return activeId_; }
bool CredentialVaultManager::setActiveVault(const QString &id) { if (!entry(id)) return setError(QStringLiteral("vault-not-found")); activeId_ = id; if (!persistIndex()) return false; emit changed(); return true; }
bool CredentialVaultManager::exists() const {
  if (entries_.isEmpty()) return false;
  for (const Entry &candidate : entries_) {
    if (candidate.vault && candidate.vault->exists()) return true;
  }
  return false;
}
bool CredentialVaultManager::isLocked() const { const Entry *candidate = activeEntry(); return !candidate || candidate->vault->isLocked(); }
bool CredentialVaultManager::isVaultLocked(const QString &id) const { const Entry *candidate = entry(id); return !candidate || candidate->vault->isLocked(); }
bool CredentialVaultManager::isActiveVaultDeviceBound() const { const Entry *candidate = activeEntry(); return candidate && candidate->vault && candidate->vault->isDeviceBound(); }
bool CredentialVaultManager::authorizeSensitiveAction(const QString &vaultId, const QString &masterPassword) {
  if (vaultId.isEmpty() || masterPassword.isEmpty() || !unlockVault(vaultId, masterPassword)) {
    sensitiveAuthorizationExpiry_.remove(vaultId);
    return false;
  }
  const qint64 now = timeProvider_ ? timeProvider_() : QDateTime::currentMSecsSinceEpoch();
  sensitiveAuthorizationExpiry_.insert(vaultId, now + sensitiveAuthorizationWindowMs(vaultId));
  return true;
}
qint64 CredentialVaultManager::sensitiveAuthorizationWindowMs(const QString &vaultId) const {
  const Entry *candidate = entry(vaultId);
  const qint64 timeoutMs = candidate && candidate->vault ? candidate->vault->autoLockTimeoutMs() : 60 * 1000;
  return std::clamp(timeoutMs, kMinSensitiveAuthorizationMs, kMaxSensitiveAuthorizationMs);
}
bool CredentialVaultManager::hasSensitiveAuthorization(const QString &vaultId) const {
  const Entry *candidate = entry(vaultId);
  if (!candidate || !candidate->vault || candidate->vault->isLocked()) return false;
  const qint64 now = timeProvider_ ? timeProvider_() : QDateTime::currentMSecsSinceEpoch();
  return sensitiveAuthorizationExpiry_.value(vaultId, 0) > now;
}
void CredentialVaultManager::clearSensitiveAuthorization(const QString &vaultId) {
  if (vaultId.isEmpty()) sensitiveAuthorizationExpiry_.clear();
  else sensitiveAuthorizationExpiry_.remove(vaultId);
}
QString CredentialVaultManager::lastError() const { if (!lastError_.isEmpty()) return lastError_; const Entry *candidate = activeEntry(); return candidate ? candidate->vault->lastError() : QStringLiteral("vault-not-found"); }
int CredentialVaultManager::autoLockTimeoutMs() const { const Entry *candidate = activeEntry(); return candidate ? candidate->vault->autoLockTimeoutMs() : 60000; }
bool CredentialVaultManager::setAutoLockTimeoutMs(int timeoutMs) {
  if (entries_.isEmpty()) return setError(QStringLiteral("vault-not-found"));
  bool anyOk = false;
  for (Entry &candidate : entries_) {
    if (candidate.vault && candidate.vault->setAutoLockTimeoutMs(timeoutMs)) {
      anyOk = true;
    } else if (candidate.vault) {
      lastError_ = candidate.vault->lastError();
    }
  }
  if (anyOk) emit changed();
  return anyOk;
}

bool CredentialVaultManager::isUnlockRateLimited() const {
  const Entry *candidate = activeEntry();
  return candidate && candidate->vault ? candidate->vault->isUnlockRateLimited() : false;
}

bool CredentialVaultManager::isVaultUnlockRateLimited(const QString &vaultId) const {
  const Entry *candidate = entry(vaultId);
  return candidate && candidate->vault ? candidate->vault->isUnlockRateLimited() : false;
}

int CredentialVaultManager::remainingUnlockCooldownSeconds() const {
  const Entry *candidate = activeEntry();
  return candidate && candidate->vault ? candidate->vault->remainingUnlockCooldownSeconds() : 0;
}

int CredentialVaultManager::remainingVaultUnlockCooldownSeconds(const QString &vaultId) const {
  const Entry *candidate = entry(vaultId);
  return candidate && candidate->vault ? candidate->vault->remainingUnlockCooldownSeconds() : 0;
}

int CredentialVaultManager::failedUnlockAttempts() const {
  const Entry *candidate = activeEntry();
  return candidate && candidate->vault ? candidate->vault->failedUnlockAttempts() : 0;
}

void CredentialVaultManager::resetFailedUnlockAttempts() {
  Entry *candidate = activeEntry();
  if (candidate && candidate->vault) {
    candidate->vault->resetFailedUnlockAttempts();
  }
}

void CredentialVaultManager::setTimeProviderForTesting(std::function<qint64()> provider) {
  timeProvider_ = provider;
  for (Entry &candidate : entries_) {
    if (candidate.vault) {
      candidate.vault->setTimeProviderForTesting(provider);
    }
  }
}

bool CredentialVaultManager::create(const QString &masterPassword) { return createVault(I18n::text(QStringLiteral("passwords.default_vault_name")), masterPassword); }
bool CredentialVaultManager::createVault(const QString &rawName, const QString &masterPassword, QString *id) {
  QMutexLocker listLock(&vaultListMutex_);
  const QString name = normalizedName(rawName); if (name.isEmpty() || entries_.size() >= kMaxVaults) return setError(QStringLiteral("invalid-vault-name"));
  for (const Entry &candidate : entries_) if (candidate.name.compare(name, Qt::CaseInsensitive) == 0) return setError(QStringLiteral("duplicate-vault-name"));
  const QString vaultId = QUuid::createUuid().toString(QUuid::WithoutBraces); auto *vault = new CredentialVault(dataDirectory_, this, vaultId);
  if (timeProvider_) vault->setTimeProviderForTesting(timeProvider_);
  vault->setKeyringContext(I18n::text(QStringLiteral("passwords.keyring_label")).arg(name), profileTag_);
  if (!vault->create(masterPassword)) { lastError_ = vault->lastError(); vault->deleteLater(); return false; }
  entries_.append({vaultId, name, vault, false}); attach(&entries_.last()); activeId_ = vaultId;
  if (!persistIndex()) { vault->reset(); entries_.removeLast(); return false; }
  if (id) *id = vaultId;
  emit vaultCreated(vaultId);
  emit lockStateChanged(false); emit changed(); return true;
}
bool CredentialVaultManager::unlock(const QString &masterPassword) { return unlockVault(activeId_, masterPassword); }
bool CredentialVaultManager::unlockVault(const QString &id, const QString &masterPassword) { Entry *candidate = entry(id); if (!candidate) return setError(QStringLiteral("vault-not-found")); const bool ok = candidate->vault->unlock(masterPassword); if (!ok) lastError_ = candidate->vault->lastError(); return ok; }
QString CredentialVaultManager::owningVaultId(const QString &recordId) const { QString vaultId, localId; if (splitId(recordId, &vaultId, &localId) && entry(vaultId)) return vaultId; return entry(activeId_) ? activeId_ : QString{}; }
void CredentialVaultManager::lock() { clearSensitiveAuthorization(); for (Entry &candidate : entries_) candidate.vault->lock(); }
void CredentialVaultManager::lockVault(const QString &id) { clearSensitiveAuthorization(id); if (Entry *candidate = entry(id)) candidate->vault->lock(); }
bool CredentialVaultManager::deleteVault(const QString &id) { QMutexLocker listLock(&vaultListMutex_); Entry *candidate = entry(id); if (!candidate) return setError(QStringLiteral("vault-not-found")); if (!candidate->vault->reset()) { lastError_ = candidate->vault->lastError(); return false; } clearSensitiveAuthorization(id); const int index = int(candidate - entries_.data()); candidate->vault->deleteLater(); entries_.removeAt(index); if (activeId_ == id) activeId_ = entries_.isEmpty() ? QString{} : entries_.front().id; if (!persistIndex()) return false; emit changed(); return true; }
bool CredentialVaultManager::clearActiveVault() { Entry *candidate = activeEntry(); if (!candidate || candidate->vault->isLocked()) return setError(QStringLiteral("vault-locked")); for (const CredentialMetadata &record : candidate->vault->list()) if (!candidate->vault->remove(record.id)) { lastError_ = candidate->vault->lastError(); return false; } return true; }
bool CredentialVaultManager::exportAuthorizedBackup(const QString &filePath, const QString &backupPassword) const {
  if (isLocked()) return setError(QStringLiteral("backup-authorization-expired"));
  for (const Entry &candidate : entries_) {
    if (!hasSensitiveAuthorization(candidate.id))
      return setError(QStringLiteral("backup-authorization-expired"));
  }
  return exportBackup(filePath, backupPassword);
}

bool CredentialVaultManager::exportBackup(const QString &filePath, const QString &backupPassword) const {
  if (filePath.isEmpty() || !CredentialVault::isStrongMasterPassword(backupPassword)) return setError(QStringLiteral("weak-backup-password"));
  QJsonArray vaults;
  for (const Entry &candidate : entries_) {
    const QString source = candidate.legacyStorage ? dataDirectory_ + QStringLiteral("/credential-vault/vault-v2.json") : dataDirectory_ + QStringLiteral("/credential-vault/vaults/") + candidate.id + QStringLiteral("/vault-v2.json");
    QFile file(source); if (!file.open(QIODevice::ReadOnly)) return setError(QStringLiteral("backup-read-failed")); const QByteArray bytes = file.readAll();
    if (bytes.isEmpty() || bytes.size() > 16 * 1024 * 1024 || !validEnvelope(bytes)) return setError(QStringLiteral("invalid-vault"));
    QJsonObject vaultObj{{QStringLiteral("name"), candidate.name}, {QStringLiteral("vault"), QString::fromLatin1(encoded(bytes))}};
    if (candidate.vault) {
      QByteArray devSecret;
      if (!candidate.vault->exportDeviceSecret(&devSecret)) {
        wipe(&devSecret);
        return setError(QStringLiteral("backup-device-secret-unavailable"));
      }
      if (!devSecret.isEmpty()) vaultObj.insert(QStringLiteral("deviceSecret"), QString::fromLatin1(encoded(devSecret)));
      wipe(&devSecret);
    }
    vaults.append(vaultObj);
  }
  QByteArray json = QJsonDocument(QJsonObject{{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("vaults"), vaults}}).toJson(QJsonDocument::Compact), salt, nonce, key, ciphertext, tag;
  if (legacyBackupFormatForTesting_) {
    // Test-only: the pre-.dlvault JSON archive, to prove legacy backups still import.
    const bool legacyOk = randomBytes(&salt, 16) && randomBytes(&nonce, kBackupNonceBytes) && backupKey(backupPassword, salt, &key) && backupCipher(true, key, nonce, json, &ciphertext, &tag);
    wipe(&json); wipe(&key); if (!legacyOk) { wipe(&ciphertext); return setError(QStringLiteral("backup-crypto-failed")); }
    const QJsonObject archive{{QStringLiteral("format"), QStringLiteral("DaliNira encrypted vault backup")}, {QStringLiteral("schemaVersion"), 1}, {QStringLiteral("kdf"), QStringLiteral("PBKDF2-HMAC-SHA256")}, {QStringLiteral("iterations"), kBackupIterations}, {QStringLiteral("salt"), QString::fromLatin1(encoded(salt))}, {QStringLiteral("nonce"), QString::fromLatin1(encoded(nonce))}, {QStringLiteral("tag"), QString::fromLatin1(encoded(tag))}, {QStringLiteral("ciphertext"), QString::fromLatin1(encoded(ciphertext))}};
    QSaveFile legacy(filePath); const QByteArray bytes = QJsonDocument(archive).toJson(QJsonDocument::Compact);
    return legacy.open(QIODevice::WriteOnly) && legacy.write(bytes) == bytes.size() && legacy.commit() ? true : setError(QStringLiteral("backup-write-failed"));
  }
  QByteArray plain; putU32(&plain, quint32(json.size())); plain.append(json); wipe(&json);
  plain.append(QByteArray((kDlVaultPadBlock - plain.size() % kDlVaultPadBlock) % kDlVaultPadBlock, '\0'));
  bool ok = randomBytes(&salt, kDlVaultSaltBytes) && randomBytes(&nonce, kBackupNonceBytes) && scryptBackupKey(backupPassword, salt, &key);
  const QByteArray header = dlVaultHeader(salt, nonce, quint32(plain.size()));  // GCM ciphertext length == plaintext length
  ok = ok && backupCipher(true, key, nonce, plain, &ciphertext, &tag, header) && ciphertext.size() == plain.size();
  wipe(&plain); wipe(&key); if (!ok) { wipe(&ciphertext); return setError(QStringLiteral("backup-crypto-failed")); }
  QByteArray output = header + ciphertext + tag;
  QSaveFile target(filePath); const bool written = target.open(QIODevice::WriteOnly) && target.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) && target.write(output) == output.size() && target.commit(); QFile::setPermissions(filePath, QFileDevice::ReadOwner | QFileDevice::WriteOwner); wipe(&ciphertext); wipe(&tag); return written ? true : setError(QStringLiteral("backup-write-failed"));
}
bool CredentialVaultManager::importBackup(const QString &filePath, const QString &backupPassword, QStringList *importedVaultNames) {
  QMutexLocker listLock(&vaultListMutex_);
  if (importedVaultNames) importedVaultNames->clear();
  if (!CredentialVault::isStrongMasterPassword(backupPassword)) return setError(QStringLiteral("weak-backup-password"));
  QFile source(filePath); if (!source.open(QIODevice::ReadOnly) || source.size() <= 0 || source.size() > kMaxBackupBytes) return setError(QStringLiteral("backup-read-failed"));
  const QByteArray fileBytes = source.readAll(); QByteArray plain;
  if (isDlVault(fileBytes)) {
    bool wellFormed = false;
    plain = openDlVault(fileBytes, backupPassword, &wellFormed);
    if (!wellFormed) return setError(QStringLiteral("invalid-backup"));
    if (plain.isEmpty()) return setError(QStringLiteral("invalid-backup-password-or-file"));
  } else {
    // Legacy JSON backups (.dalinira-vault-backup) stay importable; new backups are always .dlvault.
    const QJsonObject archive = QJsonDocument::fromJson(fileBytes).object(); if (archive.value(QStringLiteral("format")).toString() != QLatin1String("DaliNira encrypted vault backup") || archive.value(QStringLiteral("schemaVersion")).toInt() != 1 || archive.value(QStringLiteral("kdf")).toString() != QLatin1String("PBKDF2-HMAC-SHA256") || archive.value(QStringLiteral("iterations")).toInt() != kBackupIterations) return setError(QStringLiteral("invalid-backup"));
    QByteArray salt = decoded(archive.value(QStringLiteral("salt"))), nonce = decoded(archive.value(QStringLiteral("nonce"))), tag = decoded(archive.value(QStringLiteral("tag"))), ciphertext = decoded(archive.value(QStringLiteral("ciphertext"))), key;
    const bool decrypted = salt.size() == 16 && nonce.size() == kBackupNonceBytes && tag.size() == kBackupTagBytes && !ciphertext.isEmpty() && ciphertext.size() <= kMaxBackupBytes && backupKey(backupPassword, salt, &key) && backupCipher(false, key, nonce, ciphertext, &plain, &tag); wipe(&key); wipe(&ciphertext); if (!decrypted) { wipe(&plain); return setError(QStringLiteral("invalid-backup-password-or-file")); }
  }
  const QJsonObject payload = QJsonDocument::fromJson(plain).object(); wipe(&plain); const QJsonArray vaults = payload.value(QStringLiteral("vaults")).toArray(); if (payload.value(QStringLiteral("schemaVersion")).toInt() != 1 || vaults.isEmpty() || vaults.size() + entries_.size() > kMaxVaults) return setError(QStringLiteral("invalid-backup"));
  QVector<Entry> imported;
  for (const QJsonValue &value : vaults) {
    const QJsonObject object = value.toObject(); const QString name = normalizedName(object.value(QStringLiteral("name")).toString()); const QByteArray bytes = decoded(object.value(QStringLiteral("vault")));
    QByteArray devSecret = decoded(object.value(QStringLiteral("deviceSecret")));
    bool duplicate = name.isEmpty(); for (const Entry &candidate : entries_) duplicate = duplicate || candidate.name.compare(name, Qt::CaseInsensitive) == 0; for (const Entry &candidate : imported) duplicate = duplicate || candidate.name.compare(name, Qt::CaseInsensitive) == 0;
    if (duplicate || bytes.isEmpty() || bytes.size() > 16 * 1024 * 1024 || !validEnvelope(bytes)) continue;
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces); const QString path = dataDirectory_ + QStringLiteral("/credential-vault/vaults/") + id; QDir().mkpath(path); QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner); QSaveFile target(path + QStringLiteral("/vault-v2.json")); if (!target.open(QIODevice::WriteOnly) || !target.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) || target.write(bytes) != bytes.size() || !target.commit()) { for (const Entry &created : imported) QDir(dataDirectory_ + QStringLiteral("/credential-vault/vaults/") + created.id).removeRecursively(); return setError(QStringLiteral("backup-import-write-failed")); } QFile::setPermissions(path + QStringLiteral("/vault-v2.json"), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    auto *vault = new CredentialVault(dataDirectory_, this, id);
    vault->setKeyringContext(I18n::text(QStringLiteral("passwords.keyring_label")).arg(name), profileTag_);
    const QJsonObject importedEnvelope = QJsonDocument::fromJson(bytes).object();
    const bool deviceBound = importedEnvelope.value(QStringLiteral("schemaVersion")).toInt() >= 3 &&
        importedEnvelope.value(QStringLiteral("deviceBinding")).toString() == QLatin1String("secret-service");
    if (deviceBound && (devSecret.size() != kBackupKeyBytes || !vault->importDeviceSecret(devSecret))) {
      wipe(&devSecret);
      vault->deleteLater();
      QDir(path).removeRecursively();
      for (const Entry &created : imported) {
        if (created.vault) created.vault->reset();
        QDir(dataDirectory_ + QStringLiteral("/credential-vault/vaults/") + created.id).removeRecursively();
      }
      return setError(QStringLiteral("backup-device-secret-unavailable"));
    }
    wipe(&devSecret);
    if (timeProvider_) vault->setTimeProviderForTesting(timeProvider_);
    imported.append({id, name, vault, false});
  }
  if (imported.isEmpty()) return setError(QStringLiteral("backup-no-new-vaults"));
  for (Entry &candidate : imported) { entries_.append(candidate); attach(&entries_.last()); if (importedVaultNames) importedVaultNames->append(candidate.name); }
  if (!activeEntry()) activeId_ = entries_.front().id;
  if (!persistIndex()) return false;
  emit changed(); return true;
}
bool CredentialVaultManager::save(const CredentialSecret &secret, bool *updated) { return saveToVault(activeId_, secret, updated); }
bool CredentialVaultManager::saveToVault(const QString &id, const CredentialSecret &secret, bool *updated) {
  Entry *candidate = entry(id);
  if (!candidate) return setError(QStringLiteral("vault-not-found"));
  const bool ok = candidate->vault->save(secret, updated);
  if (!ok) {
    lastError_ = candidate->vault->lastError();
  } else if (!secret.category.trimmed().isEmpty()) {
    addCategory(secret.category, id);
  }
  return ok;
}
bool CredentialVaultManager::update(const QString &id, const CredentialSecret &secret) {
  QString vaultId, recordId;
  if (!splitId(id, &vaultId, &recordId)) { vaultId = activeId_; recordId = id; }
  Entry *candidate = entry(vaultId);
  if (!candidate) return setError(QStringLiteral("vault-not-found"));
  const bool ok = candidate->vault->update(recordId, secret);
  if (!ok) {
    lastError_ = candidate->vault->lastError();
  } else if (!secret.category.trimmed().isEmpty()) {
    addCategory(secret.category, vaultId);
  }
  return ok;
}
bool CredentialVaultManager::moveToCategory(const QString &id, const QString &category) {
  QString vaultId, recordId;
  if (!splitId(id, &vaultId, &recordId)) { vaultId = activeId_; recordId = id; }
  Entry *candidate = entry(vaultId);
  if (!candidate) return setError(QStringLiteral("vault-not-found"));
  const QString clean = category.trimmed().left(60);
  const bool ok = candidate->vault->moveToCategory(recordId, clean);
  if (!ok) {
    lastError_ = candidate->vault->lastError();
  } else if (!clean.isEmpty()) {
    addCategory(clean, vaultId);
  }
  return ok;
}
QStringList CredentialVaultManager::categories(const QString &vaultId) const {
  const QString targetId = vaultId.isEmpty() ? activeId_ : vaultId;
  QStringList result;
  auto appendUnique = [&result](const QString &raw) {
    const QString clean = raw.trimmed().left(60);
    if (clean.isEmpty()) return;
    for (const QString &existing : result) {
      if (existing.compare(clean, Qt::CaseInsensitive) == 0) return;
    }
    result.append(clean);
  };
  if (!targetId.isEmpty()) {
    QFile file(dataDirectory_ + QStringLiteral("/credential-vault/categories.json"));
    if (file.open(QIODevice::ReadOnly)) {
      const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
      for (const QJsonValue &v : root.value(targetId).toArray()) appendUnique(v.toString());
    }
    if (const Entry *candidate = entry(targetId); candidate && candidate->vault && !candidate->vault->isLocked()) {
      for (const CredentialMetadata &meta : candidate->vault->list()) appendUnique(meta.category);
    }
  }
  return result;
}
bool CredentialVaultManager::addCategory(const QString &name, const QString &vaultId) {
  const QString targetId = vaultId.isEmpty() ? activeId_ : vaultId;
  const QString clean = name.trimmed().left(60);
  if (targetId.isEmpty() || clean.isEmpty() || !entry(targetId)) return setError(QStringLiteral("invalid-category"));
  QStringList list = categories(targetId);
  for (const QString &existing : list) {
    if (existing.compare(clean, Qt::CaseInsensitive) == 0) return true;
  }
  list.append(clean);
  const QString dirPath = dataDirectory_ + QStringLiteral("/credential-vault");
  QDir().mkpath(dirPath);
  const QString path = dirPath + QStringLiteral("/categories.json");
  QJsonObject root;
  if (QFile file(path); file.open(QIODevice::ReadOnly)) {
    root = QJsonDocument::fromJson(file.readAll()).object();
  }
  QJsonArray arr;
  for (const QString &item : list) arr.append(item);
  root.insert(targetId, arr);
  QSaveFile out(path);
  const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
  if (!out.open(QIODevice::WriteOnly) || !out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
      out.write(bytes) != bytes.size() || !out.commit()) {
    return setError(QStringLiteral("write-failed"));
  }
  QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  emit changed();
  return true;
}
bool CredentialVaultManager::removeCategory(const QString &name, const QString &vaultId) {
  const QString targetId = vaultId.isEmpty() ? activeId_ : vaultId;
  const QString clean = name.trimmed();
  if (targetId.isEmpty() || clean.isEmpty()) return setError(QStringLiteral("invalid-category"));
  Entry *candidate = entry(targetId);
  if (!candidate) return setError(QStringLiteral("vault-not-found"));
  if (candidate->vault && !candidate->vault->isLocked()) {
    for (const CredentialMetadata &meta : candidate->vault->list()) {
      if (meta.category.compare(clean, Qt::CaseInsensitive) == 0) {
        if (!candidate->vault->moveToCategory(meta.id, {})) {
          lastError_ = candidate->vault->lastError();
          return false;
        }
      }
    }
  }
  const QString path = dataDirectory_ + QStringLiteral("/credential-vault/categories.json");
  QJsonObject root;
  if (QFile file(path); file.open(QIODevice::ReadOnly)) {
    root = QJsonDocument::fromJson(file.readAll()).object();
  }
  QJsonArray next;
  for (const QJsonValue &v : root.value(targetId).toArray()) {
    const QString item = v.toString().trimmed();
    if (!item.isEmpty() && item.compare(clean, Qt::CaseInsensitive) != 0) next.append(item);
  }
  root.insert(targetId, next);
  QSaveFile out(path);
  const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
  if (out.open(QIODevice::WriteOnly) && out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) &&
      out.write(bytes) == bytes.size() && out.commit()) {
    QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  }
  emit changed();
  return true;
}
bool CredentialVaultManager::changeMasterPassword(const QString &currentPassword, const QString &nextPassword) { Entry *candidate = activeEntry(); if (!candidate) return setError(QStringLiteral("vault-not-found")); const bool ok = candidate->vault->changeMasterPassword(currentPassword, nextPassword); if (!ok) lastError_ = candidate->vault->lastError(); return ok; }
bool CredentialVaultManager::remove(const QString &id) { QString vaultId, recordId; if (!splitId(id, &vaultId, &recordId)) { vaultId = activeId_; recordId = id; } Entry *candidate = entry(vaultId); if (!candidate) return setError(QStringLiteral("vault-not-found")); const bool ok = candidate->vault->remove(recordId); if (!ok) lastError_ = candidate->vault->lastError(); return ok; }
bool CredentialVaultManager::hasRecoveryKey(const QString &vaultId) const { const Entry *candidate = entry(vaultId); return candidate && candidate->vault && candidate->vault->hasRecoveryKey(); }
bool CredentialVaultManager::createRecoveryKey(const QString &vaultId, QString *recoveryKey) { Entry *candidate = entry(vaultId); if (!candidate) return setError(QStringLiteral("vault-not-found")); lastError_.clear(); const bool ok = candidate->vault->createRecoveryKey(recoveryKey); if (!ok) lastError_ = candidate->vault->lastError(); return ok; }
bool CredentialVaultManager::resetMasterPasswordWithRecoveryKey(const QString &vaultId, const QString &recoveryKey, const QString &nextPassword) { Entry *candidate = entry(vaultId); if (!candidate) return setError(QStringLiteral("vault-not-found")); lastError_.clear(); const bool ok = candidate->vault->resetMasterPasswordWithRecoveryKey(recoveryKey, nextPassword); if (!ok) lastError_ = candidate->vault->lastError(); else clearSensitiveAuthorization(vaultId); return ok; }
bool CredentialVaultManager::reset() { return deleteVault(activeId_); }
QVector<CredentialMetadata> CredentialVaultManager::list() const { const Entry *candidate = activeEntry(); if (!candidate) return {}; QVector<CredentialMetadata> result = candidate->vault->list(); for (CredentialMetadata &record : result) { record.id = namespacedId(candidate->id, record.id); record.vaultId = candidate->id; record.vaultName = candidate->name; } return result; }
bool CredentialVaultManager::reveal(const QString &id, CredentialSecret *secret) const { QString vaultId, recordId; if (!splitId(id, &vaultId, &recordId)) { vaultId = activeId_; recordId = id; } const Entry *candidate = entry(vaultId); if (!candidate) return setError(QStringLiteral("vault-not-found")); const bool ok = candidate->vault->reveal(recordId, secret); if (!ok) lastError_ = candidate->vault->lastError(); return ok; }
QVector<CredentialMetadata> CredentialVaultManager::forOrigin(const QUrl &url) const { QVector<CredentialMetadata> result; const QString origin = canonicalHttpsOrigin(url); if (origin.isEmpty()) return result; for (const Entry &candidate : entries_) { if (candidate.vault->isLocked()) continue; for (CredentialMetadata record : candidate.vault->forOrigin(url)) { record.id = namespacedId(candidate.id, record.id); record.vaultId = candidate.id; record.vaultName = candidate.name; result.append(std::move(record)); } } return result; }
QVector<VaultMetadata> CredentialVaultManager::vaultsForOrigin(const QUrl &url) const {
  QVector<VaultMetadata> result;
  const QString origin = canonicalHttpsOrigin(url);
  if (origin.isEmpty()) return result;
  for (const Entry &candidate : entries_) {
    if (!candidate.vault || !candidate.vault->exists()) continue;
    // A locked vault is offered (for "unlock and fill") only when its salted
    // origin hint says it holds a login for this site; an unlocked vault only
    // when it really does.
    const bool locked = candidate.vault->isLocked();
    if (locked ? candidate.vault->hasOriginHint(origin) : candidate.vault->hasOrigin(origin)) {
      result.append({candidate.id, candidate.name, locked});
    }
  }
  return result;
}
bool CredentialVaultManager::hasMatchingCredential(const QUrl &url) const {
  if (!exists()) return false;
  return !vaultsForOrigin(url).isEmpty();
}

QString CredentialVaultManager::maskIdentity(const QString &value) {
  // Partially masks an account identifier so it is recognizable to the owner
  // but not readable over the shoulder, in screenshots or screen shares:
  //   muhannetturkmen12@gmail.com -> mu••••••12@g••••.com
  //   johndoe                     -> jo••••e
  const auto maskPart = [](const QString &part, int keepStart, int keepEnd) {
    const int n = part.size();
    if (n <= 2) return QString(qMax(n, 1), QChar(0x2022));
    keepStart = qMin(keepStart, n - 1);
    keepEnd = qMin(keepEnd, qMax(0, n - keepStart - 1));
    const int hidden = qMax(3, n - keepStart - keepEnd);
    return part.left(keepStart) + QString(qMin(hidden, 8), QChar(0x2022)) + part.right(keepEnd);
  };
  const QString v = value.trimmed();
  if (v.isEmpty()) return {};
  const int at = v.indexOf(QLatin1Char('@'));
  if (at > 0 && at < v.size() - 1) {
    const QString local = v.left(at);
    const QString domain = v.mid(at + 1);
    const int dot = domain.lastIndexOf(QLatin1Char('.'));
    const QString domainName = dot > 0 ? domain.left(dot) : domain;
    const QString tld = dot > 0 ? domain.mid(dot) : QString();
    return maskPart(local, 2, local.size() > 6 ? 2 : 0) + QLatin1Char('@') +
           maskPart(domainName, 1, 0) + tld;
  }
  return maskPart(v, 2, v.size() > 6 ? 1 : 0);
}

bool CredentialVaultManager::hasSavedOriginForUi(const QUrl &url) const {
  if (!exists()) return false;
  const QString origin = canonicalHttpsOrigin(url);
  if (origin.isEmpty()) return false;
  for (const Entry &candidate : entries_) {
    if (candidate.vault && candidate.vault->exists() && candidate.vault->hasOriginHint(origin)) {
      return true;
    }
  }
  return false;
}

int CredentialVaultManager::sweepOrphanedKeyringItems() {
  QMutexLocker listLock(&vaultListMutex_);
  // A vault index that failed to load would make every key look orphaned.
  if (!indexHealthy_ || profileTag_.isEmpty()) return -1;
  QStringList known;
  bool legacyVault = false;
  for (const Entry &candidate : entries_) {
    if (candidate.legacyStorage) legacyVault = true;
    else known.append(candidate.id);
  }
  QStringList ids;
  if (!DeviceKeyring::listProfileKeyIds(profileTag_, &ids)) return -1;
  static const QRegularExpression vaultKey(QStringLiteral(
      "^([a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12})-([0-9a-f]{32}|nosalt)$"));
  static const QRegularExpression legacyKey(QStringLiteral("^primary-([0-9a-f]{32}|nosalt)$"));
  int removed = 0;
  for (const QString &keyId : ids) {
    const QRegularExpressionMatch match = vaultKey.match(keyId);
    const bool orphan = match.hasMatch() ? !known.contains(match.captured(1))
                                         : legacyKey.match(keyId).hasMatch() && !legacyVault;
    if (orphan && DeviceKeyring::clearProfileSecret(keyId, profileTag_)) ++removed;
  }
  return removed;
}
