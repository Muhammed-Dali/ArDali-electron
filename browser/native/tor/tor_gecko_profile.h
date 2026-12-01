#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <optional>

namespace dalinira::tor {

// Policy for Gecko Remote Settings inside a Tor Gecko profile.
// Security rationale: blindly disabling Remote Settings / CRLite weakens TLS
// certificate revocation checks. By default, Remote Settings stays enabled with
// cryptographic signature verification and built-in root CAs, routed strictly
// through the Tor SOCKS5 Unix socket (network.proxy.allow_bypass=false,
// network.proxy.failover_direct=false, kernel CLONE_NEWNET), while non-security
// telemetry/region/Normandy beacons are disabled.
enum class TorRemoteSettingsPolicy {
  // Recommended default: keep CRLite/OneCRL & signature verification active,
  // load bundled dumps immediately, and allow updates ONLY via Tor SOCKS5.
  TorProxiedWithBuiltInCerts,
  // Offline/local-dump-only mode for sealed environments (still enforces
  // built-in roots, CRLite mode 2, and OCSP stapling).
  LocalDumpOnly,
};

struct TorGeckoProfileConfig {
  // Dedicated private (0700) Tor profile directory. MUST be disjoint from any
  // normal DaliNira profile or data directory.
  QString profileDirectory;
  // Optional normal DaliNira profile / data directories that MUST NOT overlap
  // with profileDirectory (neither equal, parent, nor child).
  QStringList forbiddenNormalDirectories;
  // Path to the verified Tor SOCKS5 Unix socket as seen INSIDE TorNetworkJail
  // (e.g., "/run/tor-socks/socks.sock").
  QString jailedSocksSocketPath;
  // Path to the host update-disable policy JSON as seen INSIDE TorNetworkJail.
  QString updatePolicyFile;
  // Approved Decision D3: WebRTC disabled in Tor sessions.
  bool disableWebRtc = true;
  // Approved Decision D5: uBlock Origin disabled by default in Tor profile
  // (normal DaliNira profile's uBlock Origin remains untouched).
  bool disableBundledExtensions = true;
  // F4 anonymity & fingerprinting hardening (uniform Gecko RFP, no random
  // per-user fingerprint noise; does not claim Tor Browser equivalence).
  bool enableResistFingerprinting = true;
  bool enableLetterboxing = true;
  bool spoofEnglishLocale = true;
  // HTTPS-Only mode defaults on in Tor profile (Tor Browser parity);
  // may be disabled only in offline plain-HTTP fixture tests.
  bool httpsOnlyMode = true;
  // Remote Settings security policy (never blindly disables certificate safety).
  TorRemoteSettingsPolicy remoteSettingsPolicy = TorRemoteSettingsPolicy::TorProxiedWithBuiltInCerts;
};

// Returns true iff two canonical/cleaned absolute directory paths are strictly
// disjoint (not identical, and neither is an ancestor of the other).
bool areDisjointDirectories(const QString &dirA, const QString &dirB);

// Validates a TorGeckoProfileConfig without mutating disk.
bool validateTorGeckoProfileConfig(const TorGeckoProfileConfig &config, QString *error = nullptr);

// Builds DaliNira's hardened Tor-only Gecko user.js (marked with DaliNira's
// standard marker). Never touches normal profile preferences.
std::optional<QByteArray> buildTorUserJs(const TorGeckoProfileConfig &config, QString *error = nullptr);

// Creates/verifies the private 0700 Tor profile directory (refusing symlinks
// and any overlap with normal DaliNira directories) and atomically installs
// its hardened 0600 user.js (O_EXCL|O_NOFOLLOW temp + fsync + rename + dir fsync).
bool prepareTorGeckoProfile(const TorGeckoProfileConfig &config, QString *error = nullptr);

}  // namespace dalinira::tor
