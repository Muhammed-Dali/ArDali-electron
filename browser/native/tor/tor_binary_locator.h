#pragma once

#include <QString>
#include <QStringList>

namespace dalinira::tor {

// Resolves the official C Tor binary for DaliNira without requiring the user
// to install packages manually, run terminal commands, or grant sudo.
//
// Resolution order (fail-closed):
//   1. Explicit override path (testing / operator config only, strictly validated)
//   2. Bundled DaliNira distribution paths next to the application binary:
//        <appDir>/tor/tor
//        <appDir>/../lib/dalinira/tor/tor
//        <appDir>/../libexec/dalinira/tor
//      If a sibling `tor-manifest.json` exists, its declared SHA-256 MUST match
//      the binary's computed SHA-256 (otherwise resolution fails closed).
//   3. Optional development fallback (`/usr/bin/tor`) ONLY when
//      `allowSystemFallback` is true.
//
// Every candidate is verified with TorProcess::validateBinaryPath (regular file,
// owned by root or current operator, not group/world-writable, executable).
struct TorBinaryLocatorOptions {
  QString applicationDirPath;
  QString explicitBinaryPath;
  QString expectedSha256Hex;
  bool allowSystemFallback = true;
  bool requireBundledManifest = false;
  bool requireOfficialBundle = false;
};

struct TorBinaryResolution {
  bool ok = false;
  bool isBundled = false;
  QString binaryPath;
  QString computedSha256;
  QString manifestVersion;
  QString manifestPath;
  QString officialBundleDirectory;
  QString error;
};

// Computes streaming SHA-256 hex digest of an existing regular file without
// following symlinks (`O_NOFOLLOW | O_CLOEXEC`).
bool computeRegularFileSha256(const QString &path, QString *sha256Hex, QString *error = nullptr);

// Resolves and verifies the official C Tor executable according to `options`.
TorBinaryResolution locateTorBinary(const TorBinaryLocatorOptions &options);

// Returns the ordered bundled search candidates for a given application dir.
QStringList bundledTorBinaryCandidates(const QString &applicationDirPath);

}  // namespace dalinira::tor
