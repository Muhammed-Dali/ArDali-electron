#include "credential_vault.h"
#include "credential_vault_manager.h"
#include "device_keyring.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QMap>

#include <cassert>
#include <cstdio>
#include <iostream>

namespace {
class MockKeyringProvider : public DeviceKeyring::Provider {
 public:
  bool available = true;
  bool storeSucceeds = true;
  bool loadSucceeds = true;
  QMap<QString, QByteArray> storage;
  int clearCalls = 0;
  int storeCalls = 0;
  int loadCalls = 0;

  bool isAvailable() const override { return available; }
  bool storeSecret(const QString &vaultKeyId, const QByteArray &secret) override {
    if (!available || !storeSucceeds) return false;
    ++storeCalls;
    storage[vaultKeyId] = secret;
    return true;
  }
  bool loadSecret(const QString &vaultKeyId, QByteArray *secret) override {
    if (!available || !loadSucceeds || !storage.contains(vaultKeyId)) return false;
    ++loadCalls;
    *secret = storage.value(vaultKeyId);
    return true;
  }
  bool clearSecret(const QString &vaultKeyId) override {
    if (!available) return false;
    ++clearCalls;
    storage.remove(vaultKeyId);
    tags.remove(vaultKeyId);
    labels.remove(vaultKeyId);
    return true;
  }
  // Item attributes beyond vault_id (keyring labels, owning profile).
  bool listSucceeds = true;
  QMap<QString, QString> tags;
  QMap<QString, QString> labels;
  bool storeSecretWithContext(const QString &vaultKeyId, const QByteArray &secret,
                              const QString &label, const QString &profileTag) override {
    if (!storeSecret(vaultKeyId, secret)) return false;
    tags[vaultKeyId] = profileTag;
    labels[vaultKeyId] = label;
    return true;
  }
  bool listProfileKeyIds(const QString &profileTag, QStringList *ids) override {
    if (!available || !listSucceeds || !ids) return false;
    ids->clear();
    for (auto it = tags.cbegin(); it != tags.cend(); ++it)
      if (it.value() == profileTag && storage.contains(it.key())) ids->append(it.key());
    return true;
  }
  bool clearProfileSecret(const QString &vaultKeyId, const QString &profileTag) override {
    if (!available || tags.value(vaultKeyId) != profileTag || !storage.contains(vaultKeyId)) return false;
    storage.remove(vaultKeyId);
    tags.remove(vaultKeyId);
    labels.remove(vaultKeyId);
    return true;
  }
};
}

int main() {
  std::cout << "Starting DaliNira Credential Vault Security & Keyring Test Suite..." << std::endl;

  // 0. A test never writes to the user's real Secret Service (CTest runs every
  // test through scripts/isolated-test-run.py, which keeps the session bus).
  {
    std::cout << "[RUN] Real keyring is unreachable in an isolated test run" << std::endl;
    if (DeviceKeyring::isIsolatedTestRun()) {
      assert(!DeviceKeyring::isAvailable());
      assert(!DeviceKeyring::storeSecret(QStringLiteral("must-not-reach-real-keyring"), QByteArrayLiteral("x")));
      QTemporaryDir root; assert(root.isValid());
      CredentialVault vault(root.path());
      assert(vault.create(QStringLiteral("IsolatedMaster#2026")));
      assert(!vault.isDeviceBound() && vault.deviceBinding() == QStringLiteral("none"));
      std::cout << "[PASS] Real keyring is unreachable in an isolated test run" << std::endl;
    } else {
      std::cout << "[WARN] not run through scripts/isolated-test-run.py: vaults below without a mock keyring may reach the real keyring" << std::endl;
    }
  }

  // 1. Basic Vault Operations & Ciphertext-at-Rest Security Invariants
  {
    std::cout << "[RUN] Basic vault operations & encryption at rest" << std::endl;
    QTemporaryDir root; assert(root.isValid());
    const QString master = QStringLiteral("SyntheticMaster#2026");
    CredentialVault vault(root.path());
    assert(vault.isLocked());
    assert(!vault.create(QStringLiteral("weak")));
    assert(vault.create(master));
    bool updated = false;
    const bool saved = vault.save({QStringLiteral("https://example.com"), QStringLiteral("test-user"), QStringLiteral("synthetic-secret-A"), QStringLiteral("aWNvbg==")}, &updated);
    if (!saved) { std::fprintf(stderr, "%s\n", qPrintable(vault.lastError())); return 2; }
    assert(!updated);
    assert(vault.forOrigin(QUrl(QStringLiteral("https://example.com/login"))).size() == 1);
    assert(vault.forOrigin(QUrl(QStringLiteral("https://evil-example.com"))).isEmpty());
    assert(vault.forOrigin(QUrl(QStringLiteral("http://example.com"))).isEmpty());

    QFile file(root.path() + QStringLiteral("/credential-vault/vault-v2.json")); assert(file.open(QIODevice::ReadOnly)); const QByteArray bytes = file.readAll();
    assert(!bytes.contains("synthetic-secret-A") && !bytes.contains("test-user") && !bytes.contains("https://example.com"));
    const QString firstNonce = QJsonDocument::fromJson(bytes).object().value(QStringLiteral("records")).toArray().at(0).toObject().value(QStringLiteral("nonce")).toString();
    const auto first = vault.list().front();
    assert(vault.save({QStringLiteral("https://example.com"), QStringLiteral("test-user"), QStringLiteral("synthetic-secret-B"), QString{}}, &updated) && updated);
    file.close(); assert(file.open(QIODevice::ReadOnly)); const QString secondNonce = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("records")).toArray().at(0).toObject().value(QStringLiteral("nonce")).toString();
    assert(firstNonce != secondNonce);
    CredentialSecret revealed; assert(vault.reveal(first.id, &revealed) && revealed.password == QStringLiteral("synthetic-secret-B") && revealed.iconPngBase64.isEmpty());
    assert(vault.list().front().iconPngBase64.isEmpty());
    const QString changedMaster = QStringLiteral("ChangedSynthetic#2027");
    assert(vault.changeMasterPassword(master, changedMaster));
    vault.lock(); assert(vault.isLocked() && vault.list().isEmpty());
    assert(!vault.unlock(QStringLiteral("NotTheMaster#2026")));

    // A fresh process-equivalent instance is always locked and only the correct master can open it.
    CredentialVault restartedWrong(root.path()); assert(restartedWrong.isLocked());
    assert(!restartedWrong.unlock(master));
    CredentialVault restarted(root.path()); assert(restarted.unlock(changedMaster)); assert(restarted.list().size() == 1);
    assert(restarted.remove(restarted.list().front().id)); assert(restarted.list().isEmpty());
    const auto permissions = QFileInfo(root.path() + QStringLiteral("/credential-vault/vault-v2.json")).permissions();
    assert(!(permissions & (QFileDevice::ReadGroup | QFileDevice::ReadOther | QFileDevice::WriteGroup | QFileDevice::WriteOther)));
    assert(restarted.reset());
    assert(!restarted.exists() && restarted.isLocked());
    assert(!QFile::exists(root.path() + QStringLiteral("/credential-vault/vault-v2.json")));
    std::cout << "[PASS] Basic vault operations & encryption at rest" << std::endl;
  }

  // 2. OS Keyring / Device-Secret Binding (Schema v3)
  {
    std::cout << "[RUN] OS Keyring / Device-Secret Binding (Schema v3)" << std::endl;
    auto mockKeyring = std::make_shared<MockKeyringProvider>();
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);

    QTemporaryDir keyringRoot; assert(keyringRoot.isValid());
    const QString master = QStringLiteral("DeviceBoundMaster#2026");
    CredentialVault vault(keyringRoot.path());
    assert(vault.create(master));
    assert(vault.schemaVersion() == 4);
    assert(vault.isDeviceBound());
    assert(vault.deviceBinding() == QStringLiteral("secret-service"));
    assert(mockKeyring->storeCalls > 0);
    assert(!mockKeyring->storage.isEmpty());
    const QString canonicalId = vault.canonicalKeyringId();
    assert(!canonicalId.isEmpty() && !canonicalId.endsWith(QStringLiteral("-nosalt")));
    assert(mockKeyring->storage.contains(canonicalId));

    // Save a secret
    assert(vault.save({QStringLiteral("https://secure.example.com"), QStringLiteral("device-user"), QStringLiteral("DeviceBoundSecret#999"), QString{}}));
    const QString recordId = vault.list().front().id;

    // Normal unlock with keyring available
    vault.lock();
    assert(vault.isLocked());
    assert(vault.unlock(master));
    CredentialSecret revealed;
    assert(vault.reveal(recordId, &revealed));
    assert(revealed.password == QStringLiteral("DeviceBoundSecret#999"));

    // Unlock fails if keyring is unavailable or secret removed
    vault.lock();
    mockKeyring->available = false;
    assert(!vault.unlock(master));
    assert(vault.lastError() == QStringLiteral("keyring-unavailable"));

    // Unlock succeeds once keyring becomes available again
    mockKeyring->available = true;
    assert(vault.unlock(master));

    // Reset clears keyring secret
    assert(vault.reset());
    assert(mockKeyring->clearCalls > 0);

    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] OS Keyring / Device-Secret Binding (Schema v3)" << std::endl;
  }

  // 2b. Recover only a cryptographically valid legacy <vault-id>-nosalt secret.
  {
    std::cout << "[RUN] Legacy nosalt keyring recovery" << std::endl;
    auto mockKeyring = std::make_shared<MockKeyringProvider>();
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);
    QTemporaryDir root; assert(root.isValid());
    const QString master = QStringLiteral("LegacyNosaltMaster#2026");
    const QString storageId = QStringLiteral("11111111-1111-1111-1111-111111111111");
    {
      CredentialVault vault(root.path(), nullptr, storageId);
      assert(vault.create(master));
      assert(vault.save({QStringLiteral("https://nosalt.example"), QStringLiteral("legacy-user"), QStringLiteral("legacy-value"), {}}));
      const QString canonical = vault.canonicalKeyringId();
      const QByteArray secret = mockKeyring->storage.take(canonical);
      assert(!secret.isEmpty());
      mockKeyring->storage.insert(storageId + QStringLiteral("-nosalt"), secret);
      vault.lock();
    }
    {
      CredentialVault recovered(root.path(), nullptr, storageId);
      assert(recovered.unlock(master));
      const QString canonical = recovered.canonicalKeyringId();
      assert(mockKeyring->storage.contains(canonical));
      assert(!mockKeyring->storage.contains(storageId + QStringLiteral("-nosalt")));
      recovered.lock();
    }
    {
      CredentialVault repeated(root.path(), nullptr, storageId);
      assert(repeated.unlock(master));
      assert(!mockKeyring->storage.contains(storageId + QStringLiteral("-nosalt")));
    }

    // An invalid compatibility secret must neither migrate nor be deleted.
    const QString badId = QStringLiteral("22222222-2222-2222-2222-222222222222");
    {
      CredentialVault bad(root.path(), nullptr, badId);
      assert(bad.create(master));
      const QString canonical = bad.canonicalKeyringId();
      mockKeyring->storage.remove(canonical);
      mockKeyring->storage.insert(badId + QStringLiteral("-nosalt"), QByteArray(32, 'x'));
      bad.lock();
    }
    {
      CredentialVault rejected(root.path(), nullptr, badId);
      assert(!rejected.unlock(master));
      assert(rejected.lastError() == QStringLiteral("keyring-unavailable"));
      assert(mockKeyring->storage.contains(badId + QStringLiteral("-nosalt")));
      assert(!mockKeyring->storage.contains(rejected.canonicalKeyringId()));
    }
    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Legacy nosalt keyring recovery" << std::endl;
  }

  // 3. Backward-Compatible Migration from Schema v2 to Schema v3
  {
    std::cout << "[RUN] Backward-Compatible Migration from Schema v2 to Schema v3" << std::endl;
    auto mockKeyring = std::make_shared<MockKeyringProvider>();

    QTemporaryDir legacyRoot; assert(legacyRoot.isValid());
    const QString master = QStringLiteral("LegacyMaster#2026");

    // Phase 1: Create a legacy vault without keyring binding
    mockKeyring->available = false;
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);
    {
      CredentialVault legacy(legacyRoot.path());
      assert(legacy.create(master));
      assert(!legacy.isDeviceBound());
      assert(legacy.deviceBinding() == QStringLiteral("none"));
      assert(legacy.save({QStringLiteral("https://legacy.example.org"), QStringLiteral("legacy-user"), QStringLiteral("OldLegacySecret#123"), QString{}}));
      legacy.lock();
    }

    // Phase 2: Open with OS keyring now available -> auto-migration occurs upon unlock
    mockKeyring->available = true;
    {
      CredentialVault migrating(legacyRoot.path());
      assert(!migrating.isDeviceBound());
      assert(migrating.unlock(master));
      // Upon unlock, it should have seamlessly upgraded to Schema v3 with device binding
      assert(migrating.schemaVersion() == 4);
      assert(migrating.isDeviceBound());
      assert(migrating.deviceBinding() == QStringLiteral("secret-service"));
      assert(mockKeyring->storeCalls > 0);

      // Verify the credential is fully intact
      CredentialSecret secret;
      assert(migrating.reveal(migrating.list().front().id, &secret));
      assert(secret.password == QStringLiteral("OldLegacySecret#123"));
      migrating.lock();
    }

    // Phase 3: Verify the migrated vault now strictly requires the keyring
    {
      CredentialVault restarted(legacyRoot.path());
      mockKeyring->available = false;
      assert(!restarted.unlock(master));
      assert(restarted.lastError() == QStringLiteral("keyring-unavailable"));

      mockKeyring->available = true;
      assert(restarted.unlock(master));
      assert(restarted.isDeviceBound());
    }

    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Backward-Compatible Migration from Schema v2 to Schema v3" << std::endl;
  }

  // 4. Corrupt / Tampered Vault & Future Version Protection
  {
    std::cout << "[RUN] Tampered ciphertext, invalid tags, and unsupported versions" << std::endl;
    const QString master = QStringLiteral("TamperMaster#2026");

    // Tampered record ciphertext / tag
    QTemporaryDir corruptRoot; CredentialVault corrupt(corruptRoot.path()); assert(corrupt.create(master));
    assert(corrupt.save({QStringLiteral("https://example.org"), QStringLiteral("tamper-user"), QStringLiteral("synthetic-tamper-value"), QString{}}));
    const QString corruptId = corrupt.list().front().id;
    const QString corruptPath = corruptRoot.path() + QStringLiteral("/credential-vault/vault-v2.json");
    QFile corruptFile(corruptPath); assert(corruptFile.open(QIODevice::ReadOnly));
    QJsonObject tampered = QJsonDocument::fromJson(corruptFile.readAll()).object();
    corruptFile.close();
    QJsonArray records = tampered.value(QStringLiteral("records")).toArray();
    QJsonObject record = records.at(0).toObject();
    QString tag = record.value(QStringLiteral("tag")).toString();
    tag[0] = (tag[0] == QLatin1Char('A')) ? QLatin1Char('B') : QLatin1Char('A');
    record.insert(QStringLiteral("tag"), tag);
    records[0] = record;
    tampered.insert(QStringLiteral("records"), records);
    assert(corruptFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
    corruptFile.write(QJsonDocument(tampered).toJson(QJsonDocument::Compact));
    corruptFile.close();
    corrupt.lock();
    CredentialVault corruptRestart(corruptRoot.path());
    assert(corruptRestart.unlock(master));
    CredentialSecret tamperedSecret;
    assert(corruptRestart.reveal(corruptId, &tamperedSecret));
    assert(tamperedSecret.username == QStringLiteral("tamper-user"));
    tamperedSecret.wipe();
    corruptRestart.lock();

    // If neither primary nor backup authenticates, unlock fails closed.
    for (const QString &candidate : {corruptPath, corruptPath + QStringLiteral(".bak")}) {
      QFile file(candidate); assert(file.open(QIODevice::ReadOnly));
      QJsonObject object = QJsonDocument::fromJson(file.readAll()).object(); file.close();
      QJsonArray candidateRecords = object.value(QStringLiteral("records")).toArray();
      QJsonObject candidateRecord = candidateRecords.at(0).toObject();
      QString candidateTag = candidateRecord.value(QStringLiteral("tag")).toString();
      candidateTag[0] = candidateTag[0] == QLatin1Char('A') ? QLatin1Char('B') : QLatin1Char('A');
      candidateRecord.insert(QStringLiteral("tag"), candidateTag);
      candidateRecords[0] = candidateRecord;
      object.insert(QStringLiteral("records"), candidateRecords);
      assert(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
      file.write(QJsonDocument(object).toJson(QJsonDocument::Compact)); file.close();
    }
    CredentialVault noRecovery(corruptRoot.path());
    assert(!noRecovery.unlock(master));
    assert(noRecovery.lastError() == QStringLiteral("corrupt-vault"));

    // Unsupported schema version protection (never overwrite unknown future vault versions)
    QTemporaryDir futureRoot;
    CredentialVault futureVault(futureRoot.path());
    assert(futureVault.create(master));
    futureVault.lock();
    const QString futurePath = futureRoot.path() + QStringLiteral("/credential-vault/vault-v2.json");
    QFile futureFile(futurePath); assert(futureFile.open(QIODevice::ReadOnly));
    QJsonObject futureObj = QJsonDocument::fromJson(futureFile.readAll()).object();
    futureFile.close();
    futureObj.insert(QStringLiteral("schemaVersion"), 99);
    assert(futureFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
    futureFile.write(QJsonDocument(futureObj).toJson(QJsonDocument::Compact));
    futureFile.close();
    QFile::remove(futurePath + QStringLiteral(".bak"));

    CredentialVault futureCheck(futureRoot.path());
    assert(!futureCheck.unlock(master));
    assert(futureCheck.lastError() == QStringLiteral("unsupported-vault-version"));
    // File remains intact and uncorrupted
    assert(QFile::exists(futurePath));
    std::cout << "[PASS] Tampered ciphertext, invalid tags, and unsupported versions" << std::endl;
  }

  // 5. Origin / Domain Canonicalization Security Invariants
  {
    std::cout << "[RUN] Origin / Domain Canonicalization Security Invariants" << std::endl;
    // Standard HTTPS canonicalization
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("https://example.com/login?token=abc#hash"))) == QStringLiteral("https://example.com"));
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("https://EXAMPLE.COM/"))) == QStringLiteral("https://example.com"));
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("https://example.com:8443/login"))) == QStringLiteral("https://example.com:8443"));
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("https://example.com:443/login"))) == QStringLiteral("https://example.com"));

    // Trailing dot normalization
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("https://example.com./login"))) == QStringLiteral("https://example.com"));

    // Punycode / IDN internationalized domain names
    const QString idnOrigin = CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("https://münchen.de/login")));
    assert(!idnOrigin.isEmpty() && idnOrigin.contains(QStringLiteral("xn--")));

    // Rejection of non-HTTPS schemes
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("http://example.com"))).isEmpty());
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("dalinira://passwords"))).isEmpty());
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("file:///etc/passwd"))).isEmpty());

    // Rejection of credentials embedded in URL
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("https://user:pass@example.com"))).isEmpty());

    // Hostile suffix protection
    const QString trusted = QStringLiteral("https://example.com");
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("https://evil-example.com"))) != trusted);
    assert(CredentialVault::canonicalHttpsOrigin(QUrl(QStringLiteral("https://example.com.attacker.org"))) != trusted);
    std::cout << "[PASS] Origin / Domain Canonicalization Security Invariants" << std::endl;
  }

  // 6. Sensitive Memory Wipe Invariant
  {
    std::cout << "[RUN] Sensitive Memory Wipe" << std::endl;
    CredentialSecret secret{QStringLiteral("https://example.com"), QStringLiteral("user"), QStringLiteral("ClearMeSecret#123"), QStringLiteral("aWNvbg==")};
    secret.wipe();
    assert(secret.origin.isEmpty());
    assert(secret.username.isEmpty());
    assert(secret.password.isEmpty());
    assert(secret.iconPngBase64.isEmpty());
    std::cout << "[PASS] Sensitive Memory Wipe" << std::endl;
  }

  // 7. Multi-Vault Management, Portable Export & Import
  {
    std::cout << "[RUN] Multi-Vault Management, Portable Export & Import" << std::endl;
    const QString master = QStringLiteral("MultiMaster#2026");
    const QString changedMaster = QStringLiteral("MultiChangedMaster#2027");

    auto mockKeyring = std::make_shared<MockKeyringProvider>();
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);
    QTemporaryDir multiRoot; CredentialVaultManager multi(multiRoot.path()); QString personalId, workId;
    assert(multi.createVault(QStringLiteral("Kişisel"), master, &personalId));
    assert(multi.saveToVault(personalId, {QStringLiteral("https://example.net"), QStringLiteral("personal-user"), QStringLiteral("personal-secret"), QString{}}));
    assert(multi.createVault(QStringLiteral("İş"), changedMaster, &workId));
    assert(multi.saveToVault(workId, {QStringLiteral("https://example.net"), QStringLiteral("work-user"), QStringLiteral("work-secret"), QString{}}));
    assert(multi.forOrigin(QUrl(QStringLiteral("https://example.net/login"))).size() == 2);
    const QVector<CredentialMetadata> ownedRecords = multi.forOrigin(QUrl(QStringLiteral("https://example.net/login")));
    for (const CredentialMetadata &record : ownedRecords) {
      assert(multi.owningVaultId(record.id) == record.vaultId);
    }
    assert(multi.setActiveVault(personalId));
    multi.lockVault(workId);
    assert(!multi.unlockVault(workId, master));
    assert(multi.unlockVault(workId, changedMaster));
    const QString backupPath = multiRoot.path() + QStringLiteral("/portable.dalinira-vault-backup");
    const QString backupPassword = QStringLiteral("BackupPassword#2026");
    multi.lockVault(personalId);
    assert(multi.exportBackup(backupPath, backupPassword));
    const QString authorizedPath = multiRoot.path() + QStringLiteral("/authorized.dalinira-vault-backup");
    assert(multi.authorizeSensitiveAction(personalId, master));
    assert(!multi.exportAuthorizedBackup(authorizedPath, backupPassword));
    assert(!QFile::exists(authorizedPath));
    assert(multi.authorizeSensitiveAction(workId, changedMaster));
    assert(multi.exportAuthorizedBackup(authorizedPath, backupPassword));
    assert(QFile::exists(authorizedPath));
    QFile backupFile(backupPath); assert(backupFile.open(QIODevice::ReadOnly)); const QByteArray backupBytes = backupFile.readAll(); assert(!backupBytes.contains("personal-secret") && !backupBytes.contains("work-secret"));
    // .dlvault: binary DaliNira signature, no readable JSON/labels/algorithm names/vault
    // names, header authenticated, size padded to 4 KiB blocks.
    {
      std::cout << "[RUN] .dlvault binary backup format" << std::endl;
      const QByteArray magic("\x89" "DLVAULT\r\n\x1a\n", 12);
      assert(backupBytes.startsWith(magic));
      assert(!backupBytes.startsWith("{"));
      for (const char *plain : {"\"format\"", "DaliNira encrypted", "PBKDF2", "scrypt", "ciphertext", "schemaVersion", "vaults"})
        assert(!backupBytes.contains(plain));
      assert(!backupBytes.contains(QStringLiteral("Kişisel").toUtf8()) && !backupBytes.contains("example.net"));
      constexpr int header = 66, tagBytes = 16;
      assert(backupBytes.size() > header + tagBytes && (backupBytes.size() - header - tagBytes) % 4096 == 0);
      QFileInfo info(backupPath);
      assert(info.permissions() == (QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser | QFileDevice::WriteUser));
      const auto writeVariant = [&](const QString &name, const QByteArray &bytes) {
        const QString path = multiRoot.path() + QLatin1Char('/') + name;
        QFile out(path); assert(out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size()); out.close();
        return path;
      };
      const auto importFails = [&](const QString &path, const QString &expectedError) {
        QTemporaryDir target; CredentialVaultManager restored(target.path()); QStringList names;
        assert(!restored.importBackup(path, backupPassword, &names) && names.isEmpty() && restored.vaults().isEmpty());
        assert(restored.lastError() == expectedError);
      };
      QByteArray salt = backupBytes; salt[20] = char(salt[20] ^ 0x01);       // salt byte: AAD + key change
      importFails(writeVariant(QStringLiteral("salt.dlvault"), salt), QStringLiteral("invalid-backup-password-or-file"));
      QByteArray body = backupBytes; body[header + 5] = char(body[header + 5] ^ 0x01);  // ciphertext byte
      importFails(writeVariant(QStringLiteral("body.dlvault"), body), QStringLiteral("invalid-backup-password-or-file"));
      QByteArray tag = backupBytes; tag[tag.size() - 1] = char(tag[tag.size() - 1] ^ 0x01);
      importFails(writeVariant(QStringLiteral("tag.dlvault"), tag), QStringLiteral("invalid-backup-password-or-file"));
      QByteArray version = backupBytes; version[13] = char(3);                // unknown format version
      importFails(writeVariant(QStringLiteral("version.dlvault"), version), QStringLiteral("invalid-backup"));
      QByteArray hugeKdf = backupBytes; hugeKdf[15] = char(30);               // attacker-chosen scrypt N
      importFails(writeVariant(QStringLiteral("kdf.dlvault"), hugeKdf), QStringLiteral("invalid-backup"));
      importFails(writeVariant(QStringLiteral("short.dlvault"), backupBytes.left(backupBytes.size() - 1)), QStringLiteral("invalid-backup"));
      importFails(writeVariant(QStringLiteral("long.dlvault"), backupBytes + QByteArray(1, '\0')), QStringLiteral("invalid-backup"));
      importFails(writeVariant(QStringLiteral("magic-only.dlvault"), magic), QStringLiteral("invalid-backup"));
      // Legacy JSON backups (.dalinira-vault-backup) still restore.
      const QString legacyPath = multiRoot.path() + QStringLiteral("/legacy.dalinira-vault-backup");
      multi.setLegacyBackupFormatForTesting(true);
      assert(multi.exportBackup(legacyPath, backupPassword));
      multi.setLegacyBackupFormatForTesting(false);
      QFile legacyFile(legacyPath); assert(legacyFile.open(QIODevice::ReadOnly));
      assert(legacyFile.readAll().startsWith("{\"ciphertext\""));
      QTemporaryDir legacyRoot; CredentialVaultManager legacyRestored(legacyRoot.path()); QStringList legacyNames;
      assert(!legacyRestored.importBackup(legacyPath, QStringLiteral("WrongBackup#2026"), &legacyNames));
      assert(legacyRestored.importBackup(legacyPath, backupPassword, &legacyNames) && legacyNames.size() == 2);
      std::cout << "[PASS] .dlvault binary backup format" << std::endl;
    }
    QTemporaryDir restoredRoot;
    {
      CredentialVaultManager restored(restoredRoot.path()); QStringList imported;
      assert(!restored.importBackup(backupPath, QStringLiteral("WrongBackup#2026"), &imported));
      assert(restored.importBackup(backupPath, backupPassword, &imported) && imported.size() == 2 && restored.vaults().size() == 2);
      assert(restored.isLocked() && restored.list().isEmpty());
    }
    // Genuine restart-equivalent reload: imported device secrets must be found
    // by their canonical salted ids rather than an in-memory cache.
    {
      CredentialVaultManager restartedRestore(restoredRoot.path());
      for (const VaultMetadata &restoredVault : restartedRestore.vaults())
        assert(restartedRestore.unlockVault(restoredVault.id, restoredVault.name == QStringLiteral("Kişisel") ? master : changedMaster));
      assert(restartedRestore.forOrigin(QUrl(QStringLiteral("https://example.net/login"))).size() == 2);
    }
    multi.lockVault(personalId);
    assert(multi.forOrigin(QUrl(QStringLiteral("https://example.net/login"))).size() == 1);
    assert(multi.unlockVault(personalId, master));
    assert(multi.forOrigin(QUrl(QStringLiteral("https://example.net/login"))).size() == 2);
    assert(multi.setActiveVault(workId) && multi.clearActiveVault() && multi.list().isEmpty());
    assert(multi.deleteVault(personalId) && multi.vaults().size() == 1);
    CredentialVaultManager multiRestart(multiRoot.path());
    assert(multiRestart.vaults().size() == 1 && multiRestart.activeVaultId() == workId);
    assert(multiRestart.unlockVault(workId, changedMaster) && multiRestart.list().isEmpty());
    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Multi-Vault Management, Portable Export & Import" << std::endl;
  }

  // 8. A device-bound backup fails closed when any required secret is missing.
  {
    std::cout << "[RUN] Device-bound backup fail-closed" << std::endl;
    auto mockKeyring = std::make_shared<MockKeyringProvider>();
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);
    QTemporaryDir root; assert(root.isValid());
    CredentialVaultManager manager(root.path());
    QString id;
    assert(manager.createVault(QStringLiteral("Bound"), QStringLiteral("BoundMaster#2026"), &id));
    manager.lockVault(id);
    mockKeyring->storage.clear();
    const QString path = root.path() + QStringLiteral("/must-not-exist.dalinira-vault-backup");
    assert(!manager.exportBackup(path, QStringLiteral("BackupMaster#2026")));
    assert(manager.lastError() == QStringLiteral("backup-device-secret-unavailable"));
    assert(!QFile::exists(path));
    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Device-bound backup fail-closed" << std::endl;
  }

  // 9. Keyed origin-index isolation and vault-scoped sensitive authorization.
  {
    std::cout << "[RUN] Keyed origin index and sensitive authorization" << std::endl;
    auto unavailableKeyring = std::make_shared<MockKeyringProvider>();
    unavailableKeyring->available = false;
    DeviceKeyring::setCustomProviderForTesting(unavailableKeyring);
    QTemporaryDir firstRoot, secondRoot;
    CredentialVault first(firstRoot.path()), second(secondRoot.path());
    assert(first.create(QStringLiteral("FirstMaster#2026")));
    assert(second.create(QStringLiteral("SecondMaster#2026")));
    const CredentialSecret common{QStringLiteral("https://same-origin.example"),
                                  QStringLiteral("fixture-user"), QStringLiteral("fixture-secret")};
    assert(first.save(common));
    assert(second.save(common));
    const auto readTokens = [](const QString &root) {
      QFile file(root + QStringLiteral("/credential-vault/origin-index.json"));
      assert(file.open(QIODevice::ReadOnly));
      const QJsonObject object = QJsonDocument::fromJson(file.readAll()).object();
      assert(object.value(QStringLiteral("version")).toInt() == 2);
      assert(!object.contains(QStringLiteral("originHashes")));
      return object.value(QStringLiteral("originTokens")).toArray();
    };
    const QJsonArray firstTokens = readTokens(firstRoot.path());
    const QJsonArray secondTokens = readTokens(secondRoot.path());
    assert(firstTokens.size() == 1 && secondTokens.size() == 1);
    assert(firstTokens.at(0).toString() != secondTokens.at(0).toString());
    assert(firstTokens.at(0).toString() != QStringLiteral("https://same-origin.example"));

    qint64 clock = 100000;
    QTemporaryDir managerRoot;
    CredentialVaultManager manager(managerRoot.path());
    manager.setTimeProviderForTesting([&clock] { return clock; });
    QString firstId, secondId;
    assert(manager.createVault(QStringLiteral("First"), QStringLiteral("FirstMaster#2026"), &firstId));
    assert(manager.createVault(QStringLiteral("Second"), QStringLiteral("SecondMaster#2026"), &secondId));
    assert(!manager.authorizeSensitiveAction(secondId, QStringLiteral("FirstMaster#2026")));
    assert(manager.authorizeSensitiveAction(secondId, QStringLiteral("SecondMaster#2026")));
    assert(manager.hasSensitiveAuthorization(secondId));
    assert(!manager.hasSensitiveAuthorization(firstId));
    const QString expiredPath = managerRoot.filePath(QStringLiteral("expired.dalinira-vault-backup"));
    const QString backupPassword = QStringLiteral("BackupPassword#2026");
    assert(manager.authorizeSensitiveAction(firstId, QStringLiteral("FirstMaster#2026")));
    clock += 60001;
    assert(!manager.hasSensitiveAuthorization(secondId));
    assert(!manager.exportAuthorizedBackup(expiredPath, backupPassword));
    assert(manager.lastError() == QStringLiteral("backup-authorization-expired"));
    assert(!QFile::exists(expiredPath));
    assert(manager.authorizeSensitiveAction(secondId, QStringLiteral("SecondMaster#2026")));
    assert(manager.authorizeSensitiveAction(firstId, QStringLiteral("FirstMaster#2026")));
    manager.lockVault(secondId);
    assert(!manager.hasSensitiveAuthorization(secondId));
    assert(!manager.exportAuthorizedBackup(expiredPath, backupPassword));
    assert(!QFile::exists(expiredPath));
    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Keyed origin index and sensitive authorization" << std::endl;
  }

  // Recovery key: forgot master password.
  {
    std::cout << "[RUN] Recovery key resets a forgotten master password" << std::endl;
    auto mockKeyring = std::make_shared<MockKeyringProvider>();
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);
    QTemporaryDir root; assert(root.isValid());
    const QString master = QStringLiteral("ForgottenMaster#2026");
    const QString next = QStringLiteral("BrandNewMaster#2026");
    QString recoveryKey;
    {
      CredentialVault vault(root.path());
      assert(vault.create(master));
      assert(vault.isDeviceBound());
      assert(!vault.hasRecoveryKey());
      assert(vault.save({QStringLiteral("https://recover.example"), QStringLiteral("ada"), QStringLiteral("KeptSecret#1"), QString{}}));
      assert(vault.createRecoveryKey(&recoveryKey));
      assert(recoveryKey.size() == 39 && recoveryKey.count(QLatin1Char('-')) == 7);
      assert(CredentialVault::normalizedRecoveryKey(recoveryKey).size() == 32);
      assert(vault.hasRecoveryKey());
      // The recovery key is never stored in clear text.
      QFile file(root.filePath(QStringLiteral("credential-vault/vault-v2.json"))); assert(file.open(QIODevice::ReadOnly));
      const QByteArray bytes = file.readAll();
      assert(!bytes.contains(recoveryKey.toLatin1()) && !bytes.contains(CredentialVault::normalizedRecoveryKey(recoveryKey).toLatin1()));
      vault.lock();
      QString unlockedKey;
      assert(!vault.createRecoveryKey(&unlockedKey) && vault.lastError() == QStringLiteral("vault-locked") && unlockedKey.isEmpty());
    }
    {
      // A fresh instance (browser restart, vault locked) still knows it has one.
      CredentialVault vault(root.path());
      assert(vault.isLocked() && vault.hasRecoveryKey());
      assert(!vault.resetMasterPasswordWithRecoveryKey(QStringLiteral("not-a-key"), next));
      assert(vault.lastError() == QStringLiteral("invalid-recovery-key") && vault.failedUnlockAttempts() == 0);
      assert(!vault.resetMasterPasswordWithRecoveryKey(recoveryKey, QStringLiteral("weak")));
      assert(vault.lastError() == QStringLiteral("weak-master-password"));
      // A well-formed key of another vault counts as a failed attempt.
      QString wrong = QStringLiteral("AAAA-AAAA-AAAA-AAAA-AAAA-AAAA-AAAA-AAAA");
      if (CredentialVault::normalizedRecoveryKey(wrong) == CredentialVault::normalizedRecoveryKey(recoveryKey)) wrong.replace(0, 1, QStringLiteral("B"));
      assert(!vault.resetMasterPasswordWithRecoveryKey(wrong, next));
      assert(vault.lastError() == QStringLiteral("invalid-recovery-key") && vault.failedUnlockAttempts() == 1 && vault.isLocked());
      vault.resetFailedUnlockAttempts();
      // Keyring missing: nothing changes.
      mockKeyring->available = false;
      assert(!vault.resetMasterPasswordWithRecoveryKey(recoveryKey, next) && vault.lastError() == QStringLiteral("keyring-unavailable"));
      mockKeyring->available = true;
      const QString oldKeyringId = vault.canonicalKeyringId();
      // Lower case, no dashes, spaces: accepted.
      const QString typed = CredentialVault::normalizedRecoveryKey(recoveryKey).toLower().insert(8, QLatin1Char(' '));
      assert(vault.resetMasterPasswordWithRecoveryKey(typed, next));
      assert(!vault.isLocked());
      assert(vault.list().size() == 1);
      CredentialSecret secret; assert(vault.reveal(vault.list().front().id, &secret) && secret.password == QStringLiteral("KeptSecret#1"));
      // The device secret moved to the new salt's keyring entry.
      assert(!mockKeyring->storage.contains(oldKeyringId) && mockKeyring->storage.contains(vault.canonicalKeyringId()));
      assert(mockKeyring->storage.size() == 1);
      vault.lock();
      assert(!vault.unlock(master) && vault.lastError() == QStringLiteral("invalid-master-password"));
      vault.resetFailedUnlockAttempts();
      assert(vault.unlock(next));
      // The new master password must differ from the current one, in both flows.
      assert(!vault.changeMasterPassword(next, next) && vault.lastError() == QStringLiteral("same-master-password"));
      vault.lock();
      assert(!vault.resetMasterPasswordWithRecoveryKey(recoveryKey, next));
      assert(vault.lastError() == QStringLiteral("same-master-password"));
      assert(vault.isLocked() && vault.failedUnlockAttempts() == 0);
      assert(vault.unlock(next));
      // A master password change keeps the recovery key valid.
      const QString third = QStringLiteral("ThirdMaster#2026");
      assert(vault.changeMasterPassword(next, third));
      vault.lock();
      assert(vault.resetMasterPasswordWithRecoveryKey(recoveryKey, next));
      // Replacing the key: only the new one works.
      QString replaced;
      assert(vault.createRecoveryKey(&replaced) && replaced != recoveryKey);
      vault.lock();
      assert(!vault.resetMasterPasswordWithRecoveryKey(recoveryKey, third) && vault.lastError() == QStringLiteral("invalid-recovery-key"));
      vault.resetFailedUnlockAttempts();
      assert(vault.resetMasterPasswordWithRecoveryKey(replaced, third));
      recoveryKey = replaced;
      vault.lock();
    }
    {
      // A tampered recovery wrap fails closed; the master password still opens the vault.
      const QString path = root.filePath(QStringLiteral("credential-vault/vault-v2.json"));
      QFile file(path); assert(file.open(QIODevice::ReadOnly));
      QJsonObject envelope = QJsonDocument::fromJson(file.readAll()).object(); file.close();
      QByteArray wrapped = QByteArray::fromBase64(envelope.value(QStringLiteral("recoveryWrappedKey")).toString().toLatin1());
      assert(wrapped.size() == 32); wrapped[3] = char(wrapped[3] ^ 0x5a);
      envelope.insert(QStringLiteral("recoveryWrappedKey"), QString::fromLatin1(wrapped.toBase64()));
      QFile::remove(path + QStringLiteral(".bak"));
      assert(file.open(QIODevice::WriteOnly | QIODevice::Truncate)); file.write(QJsonDocument(envelope).toJson(QJsonDocument::Compact)); file.close();
      CredentialVault vault(root.path());
      assert(!vault.resetMasterPasswordWithRecoveryKey(recoveryKey, master) && vault.lastError() == QStringLiteral("invalid-recovery-key"));
      vault.resetFailedUnlockAttempts();
      assert(vault.unlock(QStringLiteral("ThirdMaster#2026")) && vault.list().size() == 1);
    }
    {
      // No recovery key: reported, and a locked vault can still be deleted.
      QTemporaryDir managerRoot;
      CredentialVaultManager manager(managerRoot.path());
      QString plainId, keyedId;
      assert(manager.createVault(QStringLiteral("Plain"), master, &plainId));
      assert(manager.createVault(QStringLiteral("Keyed"), master, &keyedId));
      QString managerKey;
      assert(manager.createRecoveryKey(keyedId, &managerKey));
      manager.lock();
      assert(!manager.hasRecoveryKey(plainId) && manager.hasRecoveryKey(keyedId));
      assert(!manager.resetMasterPasswordWithRecoveryKey(plainId, managerKey, next) && manager.lastError() == QStringLiteral("no-recovery-key"));
      assert(manager.resetMasterPasswordWithRecoveryKey(keyedId, managerKey, next));
      assert(!manager.isVaultLocked(keyedId) && manager.isVaultLocked(plainId));
      assert(manager.deleteVault(plainId));
      assert(manager.vaults().size() == 1 && manager.vaults().front().id == keyedId);
      assert(!QFileInfo::exists(managerRoot.filePath(QStringLiteral("credential-vault/vaults/") + plainId + QStringLiteral("/vault-v2.json"))));
    }
    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Recovery key resets a forgotten master password" << std::endl;
  }

  // Keyring item label + profile tag, and the orphan sweep.
  {
    std::cout << "[RUN] Keyring labels and orphaned-key sweep" << std::endl;
    auto mockKeyring = std::make_shared<MockKeyringProvider>();
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);
    QTemporaryDir root, otherRoot; assert(root.isValid() && otherRoot.isValid());
    const QString master = QStringLiteral("SweepMaster#2026");
    QString liveId, ownKey;
    QString tag;
    {
      CredentialVaultManager manager(root.path());
      tag = manager.keyringProfileTag();
      assert(tag.size() == 32);
      assert(CredentialVaultManager(otherRoot.path()).keyringProfileTag() != tag);
      assert(manager.createVault(QStringLiteral("Kişisel"), master, &liveId));
      assert(mockKeyring->storage.size() == 1);
      ownKey = mockKeyring->storage.firstKey();
      assert(ownKey.startsWith(liveId + QLatin1Char('-')));
      assert(mockKeyring->tags.value(ownKey) == tag);
      assert(mockKeyring->labels.value(ownKey).contains(QStringLiteral("Kişisel")));
      assert(manager.sweepOrphanedKeyringItems() == 0);
    }
    const QByteArray secret(32, 'k');
    const auto plant = [&](const QString &id, const QString &owner) {
      mockKeyring->storage[id] = secret; mockKeyring->tags[id] = owner; mockKeyring->labels[id] = QStringLiteral("x");
    };
    const QString orphan = QStringLiteral("0b1e2c3d-4a5b-4c6d-8e9f-a0b1c2d3e4f5-0123456789abcdef0123456789abcdef");
    const QString orphanNoSalt = QStringLiteral("1b1e2c3d-4a5b-4c6d-8e9f-a0b1c2d3e4f5-nosalt");
    const QString legacyOrphan = QStringLiteral("primary-0123456789abcdef0123456789abcdef");
    const QString liveOtherSalt = liveId + QStringLiteral("-fedcba9876543210fedcba9876543210");
    const QString otherProfile = QStringLiteral("2b1e2c3d-4a5b-4c6d-8e9f-a0b1c2d3e4f5-0123456789abcdef0123456789abcdef");
    const QString unknownFormat = QStringLiteral("something-else");
    plant(orphan, tag); plant(orphanNoSalt, tag); plant(legacyOrphan, tag); plant(liveOtherSalt, tag);
    plant(otherProfile, QStringLiteral("0123456789abcdef0123456789abcdef")); plant(unknownFormat, tag);
    mockKeyring->storage[QStringLiteral("untagged-legacy")] = secret;  // pre-tag item: never listed
    {
      CredentialVaultManager manager(root.path());
      // Locked keyring / listing unknown: nothing is touched.
      mockKeyring->listSucceeds = false;
      assert(manager.sweepOrphanedKeyringItems() == -1);
      assert(mockKeyring->storage.size() == 8);
      mockKeyring->listSucceeds = true;
      assert(manager.sweepOrphanedKeyringItems() == 3);
      assert(!mockKeyring->storage.contains(orphan) && !mockKeyring->storage.contains(orphanNoSalt) &&
             !mockKeyring->storage.contains(legacyOrphan));
      // Kept: the live vault's keys (any salt), another profile's, unknown and untagged items.
      assert(mockKeyring->storage.contains(ownKey) && mockKeyring->storage.contains(liveOtherSalt) &&
             mockKeyring->storage.contains(otherProfile) && mockKeyring->storage.contains(unknownFormat) &&
             mockKeyring->storage.contains(QStringLiteral("untagged-legacy")));
      assert(manager.sweepOrphanedKeyringItems() == 0);
      assert(manager.unlockVault(liveId, master));
      manager.lock();
      // Deleting the vault removes its key; the sweep finds nothing left of it.
      assert(manager.deleteVault(liveId));
      assert(!mockKeyring->storage.contains(ownKey));
    }
    {
      // An index that does not load must not make every key look orphaned.
      plant(orphan, tag);
      QFile index(root.filePath(QStringLiteral("credential-vault/vault-index.json")));
      assert(index.open(QIODevice::WriteOnly | QIODevice::Truncate)); index.write("{broken"); index.close();
      CredentialVaultManager manager(root.path());
      assert(manager.sweepOrphanedKeyringItems() == -1);
      assert(mockKeyring->storage.contains(orphan));
    }
    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Keyring labels and orphaned-key sweep" << std::endl;
  }

  // Categories / folders encrypted persistence & moveToCategory
  {
    std::cout << "[RUN] Vault categories & moveToCategory" << std::endl;
    auto mockKeyring = std::make_shared<MockKeyringProvider>();
    mockKeyring->available = false;
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);
    QTemporaryDir root; assert(root.isValid());
    const QString master = QStringLiteral("CategoryMaster#2026");
    {
      CredentialVaultManager mgr(root.path());
      assert(mgr.create(master));
      assert(mgr.addCategory(QStringLiteral("Medya")));
      assert(mgr.addCategory(QStringLiteral("Sosyal")));
      assert(mgr.categories().contains(QStringLiteral("Medya")));
      assert(mgr.save({QStringLiteral("https://facebook.com"), QStringLiteral("alice@example.com"),
                       QStringLiteral("SecretPass#123"), {}, QStringLiteral("Sosyal")}));
      assert(mgr.list().size() == 1);
      assert(mgr.list().front().category == QStringLiteral("Sosyal"));
      const QString recId = mgr.list().front().id;

      // Move to another category
      assert(mgr.moveToCategory(recId, QStringLiteral("Medya")));
      assert(mgr.list().front().category == QStringLiteral("Medya"));

      // Updating password without specifying category preserves existing category
      bool updated = false;
      assert(mgr.save({QStringLiteral("https://facebook.com"), QStringLiteral("alice@example.com"),
                       QStringLiteral("UpdatedPass#456"), {}, {}}, &updated));
      assert(updated);
      assert(mgr.list().front().category == QStringLiteral("Medya"));

      // Lock & re-open: category stays encrypted inside vault and persists
      mgr.lock();
    }
    {
      CredentialVaultManager mgr(root.path());
      assert(mgr.categories().contains(QStringLiteral("Medya")));
      assert(mgr.unlock(master));
      assert(mgr.list().size() == 1);
      assert(mgr.list().front().category == QStringLiteral("Medya"));
      CredentialSecret revealed;
      assert(mgr.reveal(mgr.list().front().id, &revealed));
      assert(revealed.category == QStringLiteral("Medya"));
      assert(revealed.password == QStringLiteral("UpdatedPass#456"));

      // Removing a category moves records to uncategorized without deleting credentials
      assert(mgr.removeCategory(QStringLiteral("Medya")));
      assert(!mgr.categories().contains(QStringLiteral("Medya")));
      assert(mgr.list().size() == 1);
      assert(mgr.list().front().category.isEmpty());
    }
    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Vault categories & moveToCategory" << std::endl;
  }

  // Auto-lock presets: 30 s, 1, 2, 3 min accepted, everything else rejected.
  {
    std::cout << "[RUN] Auto-lock timeout presets" << std::endl;
    QSettings().remove(QStringLiteral("browser/passwords/autoLockMs"));
    QTemporaryDir root; assert(root.isValid());
    CredentialVault vault(root.path());
    assert(vault.autoLockTimeoutMs() == 60 * 1000);  // secure default: 60 s
    for (int ms : {30 * 1000, 60 * 1000, 2 * 60 * 1000, 3 * 60 * 1000}) {
      assert(vault.setAutoLockTimeoutMs(ms));
      assert(vault.autoLockTimeoutMs() == ms);
    }
    for (int ms : {0, 1000, 10 * 1000, 45 * 1000, 4 * 60 * 1000, 5 * 60 * 1000, 15 * 60 * 1000,
                   30 * 60 * 1000, 60 * 60 * 1000, -1}) {
      assert(!vault.setAutoLockTimeoutMs(ms));
      assert(vault.lastError() == QStringLiteral("invalid-auto-lock-timeout"));
      assert(vault.autoLockTimeoutMs() == 3 * 60 * 1000);  // unchanged
    }
    assert(vault.setAutoLockTimeoutMs(2 * 60 * 1000));
    {
      CredentialVault reopened(root.path());
      assert(reopened.autoLockTimeoutMs() == 2 * 60 * 1000);  // persisted
    }
    // Values stored by the former 5/15/30 min presets load clamped to 3 min,
    // never silently reset to 60 s; garbage falls back to the 60 s default.
    for (int stored : {5 * 60 * 1000, 15 * 60 * 1000, 30 * 60 * 1000}) {
      QSettings().setValue(QStringLiteral("browser/passwords/autoLockMs"), stored);
      CredentialVault legacy(root.path());
      assert(legacy.autoLockTimeoutMs() == 3 * 60 * 1000);
    }
    for (int stored : {0, -1, 1000, 45 * 1000, 60 * 60 * 1000}) {
      QSettings().setValue(QStringLiteral("browser/passwords/autoLockMs"), stored);
      CredentialVault invalid(root.path());
      assert(invalid.autoLockTimeoutMs() == 60 * 1000);
    }
    QSettings().remove(QStringLiteral("browser/passwords/autoLockMs"));
    std::cout << "[PASS] Auto-lock timeout presets" << std::endl;
  }

  // The autofill/reveal re-authentication window follows the auto-lock time.
  {
    std::cout << "[RUN] Sensitive authorization follows auto-lock timeout" << std::endl;
    auto mockKeyring = std::make_shared<MockKeyringProvider>();
    mockKeyring->available = false;
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);
    QSettings().remove(QStringLiteral("browser/passwords/autoLockMs"));
    QTemporaryDir root; assert(root.isValid());
    const QString master = QStringLiteral("WindowMaster#2026");
    qint64 clock = 500000;
    CredentialVaultManager mgr(root.path());
    mgr.setTimeProviderForTesting([&clock] { return clock; });
    QString id;
    assert(mgr.createVault(QStringLiteral("Main"), master, &id));
    assert(mgr.sensitiveAuthorizationWindowMs(id) == 60 * 1000);  // default 60 s
    for (const int timeoutMs : {30 * 1000, 60 * 1000, 2 * 60 * 1000, 3 * 60 * 1000}) {
      assert(mgr.setAutoLockTimeoutMs(timeoutMs));
      assert(mgr.sensitiveAuthorizationWindowMs(id) == timeoutMs);
      assert(mgr.authorizeSensitiveAction(id, master));
      clock += timeoutMs - 1;
      assert(mgr.hasSensitiveAuthorization(id));  // not re-prompted before the lock time
      clock += 2;
      assert(!mgr.hasSensitiveAuthorization(id));
    }
    assert(!mgr.setAutoLockTimeoutMs(5 * 60 * 1000));
    assert(mgr.sensitiveAuthorizationWindowMs(id) == 3 * 60 * 1000);  // never above 3 min
    QSettings().remove(QStringLiteral("browser/passwords/autoLockMs"));
    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Sensitive authorization follows auto-lock timeout" << std::endl;
  }

  // Account identities shown in choosers are masked, never full.
  {
    std::cout << "[RUN] Masked identities" << std::endl;
    const QString bullet(QChar(0x2022));
    assert(CredentialVaultManager::maskIdentity(QStringLiteral("muhannetturkmen12@gmail.com")) ==
           QStringLiteral("mu") + bullet.repeated(8) + QStringLiteral("12@g") + bullet.repeated(4) + QStringLiteral(".com"));
    assert(CredentialVaultManager::maskIdentity(QStringLiteral("johndoe")) ==
           QStringLiteral("jo") + bullet.repeated(4) + QStringLiteral("e"));
    assert(CredentialVaultManager::maskIdentity(QStringLiteral("  ")).isEmpty());
    for (const QString &identity : {QStringLiteral("alice.secret@example.com"), QStringLiteral("octocat-user"),
                                    QStringLiteral("ab"), QStringLiteral("a@b.c")}) {
      const QString masked = CredentialVaultManager::maskIdentity(identity);
      assert(!masked.isEmpty() && masked != identity && masked.contains(bullet));
    }
    std::cout << "[PASS] Masked identities" << std::endl;
  }

  // Locked-vault salted origin hint: unsaved sites return false while locked,
  // saved sites return true, with zero plaintext domains on disk.
  {
    std::cout << "[RUN] Locked-vault salted origin hint" << std::endl;
    auto mockKeyring = std::make_shared<MockKeyringProvider>();
    mockKeyring->available = false;
    DeviceKeyring::setCustomProviderForTesting(mockKeyring);
    QTemporaryDir root; assert(root.isValid());
    const QString master = QStringLiteral("HintMaster#2026");
    {
      CredentialVaultManager mgr(root.path());
      assert(mgr.create(master));
      assert(!mgr.hasSavedOriginForUi(QUrl(QStringLiteral("https://www.facebook.com"))));
      mgr.lock();
      assert(!mgr.hasSavedOriginForUi(QUrl(QStringLiteral("https://www.facebook.com"))));
      assert(mgr.vaultsForOrigin(QUrl(QStringLiteral("https://www.facebook.com"))).isEmpty());
      assert(!mgr.hasMatchingCredential(QUrl(QStringLiteral("https://www.facebook.com"))));
      assert(mgr.unlock(master));
      assert(mgr.save({QStringLiteral("https://github.com"), QStringLiteral("user@example.com"),
                       QStringLiteral("GitHubSecret#2026"), {}}));
      mgr.lock();
    }
    {
      CredentialVaultManager reopened(root.path());
      assert(reopened.isLocked());
      assert(reopened.hasSavedOriginForUi(QUrl(QStringLiteral("https://github.com/login"))));
      assert(!reopened.hasSavedOriginForUi(QUrl(QStringLiteral("https://www.facebook.com/"))));
      assert(!reopened.hasSavedOriginForUi(QUrl(QStringLiteral("https://www.ebay.com/"))));
      // A locked vault is offered for "unlock and fill" only on sites it
      // holds a login for; menus and the inline key agree with the popup.
      const QVector<VaultMetadata> githubVaults = reopened.vaultsForOrigin(QUrl(QStringLiteral("https://github.com/login")));
      assert(githubVaults.size() == 1 && githubVaults.first().locked);
      assert(reopened.vaultsForOrigin(QUrl(QStringLiteral("https://www.facebook.com/"))).isEmpty());
      assert(reopened.vaultsForOrigin(QUrl(QStringLiteral("http://github.com/login"))).isEmpty());
      assert(reopened.hasMatchingCredential(QUrl(QStringLiteral("https://github.com/login"))));
      assert(!reopened.hasMatchingCredential(QUrl(QStringLiteral("https://www.facebook.com/"))));
      assert(!reopened.hasMatchingCredential(QUrl(QStringLiteral("https://www.ebay.com/"))));
      // Unlocked: the exact-origin lookup gives the same answer.
      assert(reopened.unlock(master));
      assert(reopened.vaultsForOrigin(QUrl(QStringLiteral("https://github.com/"))).size() == 1);
      assert(!reopened.vaultsForOrigin(QUrl(QStringLiteral("https://github.com/"))).first().locked);
      assert(reopened.vaultsForOrigin(QUrl(QStringLiteral("https://www.facebook.com/"))).isEmpty());
      assert(!reopened.hasMatchingCredential(QUrl(QStringLiteral("https://www.facebook.com/"))));
      reopened.lock();
      // Verify zero plaintext domain in origin-index.json
      QFile idxFile(root.filePath(QStringLiteral("credential-vault/origin-index.json")));
      if (!idxFile.exists()) {
        // Multi-vault layout stores under vaults/<id>/origin-index.json
        const auto vaults = reopened.vaults();
        assert(!vaults.isEmpty());
        idxFile.setFileName(root.filePath(QStringLiteral("credential-vault/vaults/") + vaults.first().id +
                                          QStringLiteral("/origin-index.json")));
      }
      assert(idxFile.open(QIODevice::ReadOnly));
      const QByteArray raw = idxFile.readAll();
      assert(!raw.contains("github.com"));
    }
    DeviceKeyring::resetCustomProviderForTesting();
    std::cout << "[PASS] Locked-vault salted origin hint" << std::endl;
  }

  std::cout << "All DaliNira Credential Vault Security & Keyring tests passed successfully!" << std::endl;
  return 0;
}
