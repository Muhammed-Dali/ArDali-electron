#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <optional>

namespace dalinira::tor {

// Verified in Tor F1 against real Gecko ESR 153.7.0:
// SOCKS5 remote DNS is controlled by network.proxy.socks5_remote_dns (true).
// The legacy network.proxy.socks_remote_dns key applies to SOCKS4 only.
inline constexpr char kGeckoSocks5RemoteDnsPref[] = "network.proxy.socks5_remote_dns";
inline constexpr int kGeckoManualProxyType = 1;
inline constexpr int kGeckoSocksVersion = 5;

// F3 launch boundary note (recorded from F1 /proc FD audit):
// tor_network_jail MUST invoke close_range(3, ~0U, 0) (or equivalent explicit
// FD sweep) before exec so only explicitly allowlisted IPC/display descriptors
// survive into the isolated Tor Gecko host.

struct TorrcConfig {
  QString dataDirectory;
  QString socksSocketPath;
  QString controlSocketPath;
  QString cookieAuthFile;
  QString geoipFile;
  QString geoip6File;
  qint64 owningControllerPid = 0;

  // Fail-closed default: offline until caller explicitly enables networking.
  bool disableNetwork = true;
  bool sandbox = true;
  bool avoidDiskWrites = true;
  bool clientOnly = true;
  bool isolateSocksAuth = true;

  // Optional validated bridge lines (each line is emitted as "Bridge <line>").
  QStringList bridgeLines;
};

// Strict path validation for torrc directives (no whitespace, quotes, control chars, or traversal).
bool isSafeTorPath(const QString &path, QString *error = nullptr);

// Strict Unix domain socket path validation (isSafeTorPath + sun_path byte bound).
bool isSafeUnixSocketPath(const QString &path, QString *error = nullptr);

// Strict single-line bridge validation (rejects CR/LF/NUL/control chars and malformed syntax).
bool isSafeBridgeLine(const QString &line, QString *error = nullptr);

// Validates a complete TorrcConfig without performing disk I/O.
bool validateTorrcConfig(const TorrcConfig &config, QString *error = nullptr);

// Renders a deterministic, hardened torrc payload; returns std::nullopt on invalid config.
std::optional<QByteArray> renderTorrc(const TorrcConfig &config, QString *error = nullptr);

// Atomically writes torrc (0600, O_EXCL|O_NOFOLLOW temp + fsync + rename + dir fsync)
// inside an already verified operator-owned 0700 parent directory.
bool writeTorrcFile(const QString &torrcPath, const TorrcConfig &config, QString *error = nullptr);

}  // namespace dalinira::tor
