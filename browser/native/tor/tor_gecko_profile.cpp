#include "tor/tor_gecko_profile.h"
#include "tor/torrc_writer.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::tor {

namespace {

constexpr char kDaliNiraUserJsMarker[] = "// Written by DaliNira for its Gecko host at every launch.\n";

QByteArray jsonQuoted(const QString &value) {
  return QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact).mid(1).chopped(1);
}

void appendPrefBool(QByteArray &out, const char *key, bool value) {
  out += "user_pref(\"";
  out += key;
  out += "\", ";
  out += value ? "true" : "false";
  out += ");\n";
}

void appendPrefInt(QByteArray &out, const char *key, int value) {
  out += "user_pref(\"";
  out += key;
  out += "\", ";
  out += QByteArray::number(value);
  out += ");\n";
}

void appendPrefString(QByteArray &out, const char *key, const QString &value) {
  out += "user_pref(\"";
  out += key;
  out += "\", ";
  out += jsonQuoted(value);
  out += ");\n";
}

QString normalizeForDisjointCheck(const QString &path) {
  if (path.isEmpty()) return {};
  const QString cleaned = QDir::cleanPath(path);
  const QString canonical = QFileInfo(cleaned).canonicalFilePath();
  QString out = canonical.isEmpty() ? cleaned : canonical;
  while (out.size() > 1 && out.endsWith(QLatin1Char('/'))) out.chop(1);
  return out;
}

bool writeAllFsync(int fd, const QByteArray &data) {
  qsizetype written = 0;
  while (written < data.size()) {
    const ssize_t n = ::write(fd, data.constData() + written, static_cast<size_t>(data.size() - written));
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    written += n;
  }
  return ::fsync(fd) == 0;
}

bool fsyncDirectory(const QString &dirPath) {
  const int dfd = ::open(QFile::encodeName(dirPath).constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dfd < 0) return false;
  const bool ok = (::fsync(dfd) == 0);
  ::close(dfd);
  return ok;
}

}  // namespace

bool areDisjointDirectories(const QString &dirA, const QString &dirB) {
  const QString a = normalizeForDisjointCheck(dirA);
  const QString b = normalizeForDisjointCheck(dirB);
  if (a.isEmpty() || b.isEmpty()) return false;
  if (a == b) return false;
  if (a == QLatin1String("/") || b == QLatin1String("/")) return false;
  if (a.startsWith(b + QLatin1Char('/'))) return false;
  if (b.startsWith(a + QLatin1Char('/'))) return false;
  return true;
}

bool validateTorGeckoProfileConfig(const TorGeckoProfileConfig &config, QString *error) {
  if (!isSafeTorPath(config.profileDirectory, error)) return false;
  if (!isSafeUnixSocketPath(config.jailedSocksSocketPath, error)) return false;
  if (!config.updatePolicyFile.isEmpty() && !isSafeTorPath(config.updatePolicyFile, error)) return false;

  for (const QString &forbidden : config.forbiddenNormalDirectories) {
    if (forbidden.isEmpty()) continue;
    if (!areDisjointDirectories(config.profileDirectory, forbidden)) {
      if (error) {
        *error = QStringLiteral("Tor profile directory %1 overlaps normal DaliNira directory %2")
                     .arg(config.profileDirectory, forbidden);
      }
      return false;
    }
  }
  return true;
}

std::optional<QByteArray> buildTorUserJs(const TorGeckoProfileConfig &config, QString *error) {
  if (!validateTorGeckoProfileConfig(config, error)) return std::nullopt;

  QByteArray js;
  js.reserve(4096);
  js += kDaliNiraUserJsMarker;
  js += "// Tor-isolated Gecko profile preferences (DaliNira F3).\n";

  // Dedicated Tor profile marker (honored by gecko-host extensions.js, core.js,
  // and DaliNiraTorProxyIsolation.sys.mjs; never set in normal DaliNira profiles).
  appendPrefBool(js, "dalinira.tor.mode", true);
  appendPrefBool(js, "dalinira.tor.isolateSocksAuth", true);
  appendPrefBool(js, "dalinira.tor.disableBundledExtensions", config.disableBundledExtensions);

  if (!config.updatePolicyFile.isEmpty()) {
    appendPrefString(js, "browser.policies.alternatePath", config.updatePolicyFile);
  }
  appendPrefBool(js, "toolkit.policies.perUserDir", false);

  // --- Mandatory Unix-socket SOCKS5 + Remote DNS (F1 verified) ---
  appendPrefInt(js, "network.proxy.type", kGeckoManualProxyType);
  appendPrefString(js, "network.proxy.socks", QStringLiteral("file://") + config.jailedSocksSocketPath);
  appendPrefInt(js, "network.proxy.socks_port", 0);
  appendPrefInt(js, "network.proxy.socks_version", kGeckoSocksVersion);
  appendPrefBool(js, kGeckoSocks5RemoteDnsPref, true);
  appendPrefBool(js, "network.proxy.socks_remote_dns", true);
  appendPrefBool(js, "network.proxy.allow_bypass", false);
  appendPrefBool(js, "network.proxy.failover_direct", false);
  appendPrefString(js, "network.proxy.no_proxies_on", QString());
  appendPrefBool(js, "network.proxy.allow_hijacking_localhost", true);

  // --- Prevent direct DNS, DoH, QUIC/UDP, Early Hints, and speculative leaks ---
  appendPrefBool(js, "network.dns.disabled", true);
  appendPrefInt(js, "network.trr.mode", 5);
  appendPrefBool(js, "network.dns.disablePrefetch", true);
  appendPrefBool(js, "network.dns.disablePrefetchFromHTTPS", true);
  appendPrefBool(js, "network.predictor.enabled", false);
  appendPrefBool(js, "network.prefetch-next", false);
  appendPrefInt(js, "network.http.speculative-parallel-limit", 0);
  appendPrefBool(js, "network.http.http3.enable", false);
  appendPrefBool(js, "network.webtransport.enabled", false);
  appendPrefBool(js, "network.early-hints.enabled", false);
  appendPrefBool(js, "network.early-hints.preconnect.enabled", false);
  appendPrefInt(js, "network.http.connection-retry-timeout", 0);
  appendPrefBool(js, "beacon.enabled", false);
  appendPrefBool(js, "network.captive-portal-service.enabled", false);
  appendPrefBool(js, "network.connectivity-service.enabled", false);
  appendPrefBool(js, "dom.push.enabled", false);
  appendPrefBool(js, "geo.enabled", false);
  appendPrefString(js, "geo.provider.network.url", QString());
  appendPrefString(js, "browser.region.network.url", QString());
  // Custom URI schemes must stay inside the session rather than invoking
  // the desktop's protocol handlers.
  appendPrefBool(js, "network.protocol-handler.external-default", false);
  appendPrefBool(js, "network.protocol-handler.external.mailto", false);

  // --- Uniform Resist Fingerprinting, Letterboxing, Canvas/WebGL/Audio/Font/Locale (F4) ---
  // Uses Gecko ESR 153's uniform RFP rather than per-session FPP randomization
  // (+CanvasRandomization/+WebGLRandomization) so we do not generate unique
  // randomized fingerprints.
  appendPrefBool(js, "privacy.resistFingerprinting", config.enableResistFingerprinting);
  appendPrefBool(js, "privacy.resistFingerprinting.pbmode", config.enableResistFingerprinting);
  appendPrefBool(js, "privacy.resistFingerprinting.letterboxing",
                 config.enableResistFingerprinting && config.enableLetterboxing);
  appendPrefBool(js, "privacy.resistFingerprinting.block_mozAddonManager", true);
  appendPrefString(js, "privacy.resistFingerprinting.exemptedDomains", QString());
  appendPrefBool(js, "privacy.fingerprintingProtection", false);
  appendPrefBool(js, "privacy.fingerprintingProtection.pbmode", false);
  appendPrefString(js, "privacy.fingerprintingProtection.overrides", QString());
  appendPrefString(js, "privacy.fingerprintingProtection.granularOverrides", QString());
  if (config.spoofEnglishLocale) {
    appendPrefInt(js, "privacy.spoof_english", 2);
  }
  // WebGL & hardware surface reduction (kept uniform under RFP: RFP spoofs
  // VENDOR/RENDERER to "Mozilla" when debug_renderer_info stays default true).
  appendPrefBool(js, "webgl.enable-debug-renderer-info", true);
  appendPrefBool(js, "webgl.min_capability_mode", true);
  appendPrefBool(js, "dom.gamepad.enabled", false);
  appendPrefBool(js, "dom.battery.enabled", false);
  appendPrefBool(js, "media.webspeech.synth.enabled", false);
  // Font visibility clamped to BaseSystem (note: on Arch/CachyOS, uniform font
  // isolation also requires TorNetworkJail's bundled standardFontsRoot).
  appendPrefInt(js, "layout.css.font-visibility", 1);
  appendPrefInt(js, "layout.css.font-visibility.standard", 1);
  appendPrefInt(js, "layout.css.font-visibility.private", 1);
  appendPrefInt(js, "layout.css.font-visibility.trackingprotection", 1);

  // --- First-party isolation, network state partitioning, TLS session isolation (F4) ---
  appendPrefInt(js, "network.cookie.cookieBehavior", 5);
  appendPrefInt(js, "network.cookie.cookieBehavior.pbmode", 5);
  appendPrefBool(js, "privacy.partition.network_state.connection_with_proxy", true);
  appendPrefBool(js, "privacy.partition.bloburl_per_partition_key", true);
  appendPrefBool(js, "privacy.partition.serviceWorkers", true);
  appendPrefBool(js, "network.http.referer.disallowCrossSiteRelaxingDefault", true);
  appendPrefBool(js, "network.http.referer.disallowCrossSiteRelaxingDefault.top_navigation", true);
  appendPrefBool(js, "network.http.referer.hideOnionSource", true);
  appendPrefBool(js, "security.ssl.disable_session_identifiers", true);
  appendPrefInt(js, "security.tls.version.min", 3);
  appendPrefInt(js, "security.tls.version.max", 4);
  appendPrefBool(js, "security.tls.version.enable-deprecated", false);
  appendPrefBool(js, "dom.security.https_only_mode", config.httpsOnlyMode);
  appendPrefBool(js, "dom.security.https_only_mode_pbm", config.httpsOnlyMode);
  appendPrefBool(js, "dom.security.https_only_mode.upgrade_onion", false);

  // --- WebRTC disabled in Tor sessions (Approved Decision D3) ---
  if (config.disableWebRtc) {
    appendPrefBool(js, "media.peerconnection.enabled", false);
    appendPrefBool(js, "media.peerconnection.ice.proxy_only", true);
    appendPrefBool(js, "media.peerconnection.ice.no_host", true);
    appendPrefBool(js, "media.peerconnection.ice.default_address_only", true);
    appendPrefBool(js, "media.navigator.enabled", false);
  }

  // --- Preserve Gecko Sandbox Level 6 & seccomp ---
  appendPrefInt(js, "security.sandbox.content.level", 6);
  appendPrefString(js, "security.sandbox.content.write_path_whitelist", QString());
  appendPrefString(js, "security.sandbox.content.read_path_whitelist", QString());
  appendPrefString(js, "security.sandbox.content.syscall_whitelist", QString());
  appendPrefInt(js, "security.sandbox.socket.process.level", 2);

  // --- Ephemeral Tor storage isolation (no shared cookies/history/cache/vault) ---
  appendPrefBool(js, "browser.privatebrowsing.autostart", true);
  appendPrefBool(js, "browser.cache.disk.enable", false);
  appendPrefBool(js, "browser.cache.offline.enable", false);
  appendPrefBool(js, "places.history.enabled", false);
  appendPrefBool(js, "signon.rememberSignons", false);
  appendPrefBool(js, "signon.autofillForms", false);
  appendPrefBool(js, "privacy.sanitize.sanitizeOnShutdown", true);
  appendPrefBool(js, "privacy.clearOnShutdown_v2.cookiesAndStorage", true);

  // --- Extensions policy: uBlock Origin off by default in Tor profile (Decision D5) ---
  if (config.disableBundledExtensions) {
    appendPrefBool(js, "extensions.update.enabled", false);
    appendPrefBool(js, "extensions.update.autoUpdateDefault", false);
    appendPrefBool(js, "extensions.getAddons.cache.enabled", false);
    appendPrefBool(js, "extensions.systemAddon.update.enabled", false);
  }

  // --- Remote Settings & Certificate Security (never blindly disable cert safety) ---
  appendPrefBool(js, "security.enterprise_roots.enabled", false);
  appendPrefInt(js, "security.pki.crlite_mode", 2);  // Enforcing CRLite revocations
  appendPrefBool(js, "security.ssl.enable_ocsp_stapling", true);
  appendPrefBool(js, "security.ssl.enable_ocsp_must_staple", true);
  appendPrefBool(js, "services.settings.verify_signature", true);
  appendPrefString(js, "services.settings.load_dump", QStringLiteral("always"));
  // Disable non-security Normandy/telemetry while preserving signed Remote Settings
  // certificate/security updates over Tor SOCKS5.
  appendPrefBool(js, "app.normandy.enabled", false);
  appendPrefBool(js, "datareporting.healthreport.uploadEnabled", false);
  appendPrefBool(js, "datareporting.policy.dataSubmissionEnabled", false);
  appendPrefBool(js, "toolkit.telemetry.enabled", false);
  if (config.remoteSettingsPolicy == TorRemoteSettingsPolicy::LocalDumpOnly) {
    // Even in local-dump-only mode, CRLite enforcing + OCSP stapling + built-in
    // roots remain enabled; only background Remote Settings polling is paused.
    appendPrefBool(js, "services.settings.poll_interval", false);
  }

  return js;
}

bool prepareTorGeckoProfile(const TorGeckoProfileConfig &config, QString *error) {
  const std::optional<QByteArray> js = buildTorUserJs(config, error);
  if (!js.has_value()) return false;

  const QByteArray dirEnc = QFile::encodeName(config.profileDirectory);
  struct stat dst {};
  if (::lstat(dirEnc.constData(), &dst) != 0) {
    if (errno != ENOENT) {
      if (error) {
        *error = QStringLiteral("cannot stat Tor profile directory %1: %2")
                     .arg(config.profileDirectory, QString::fromLocal8Bit(std::strerror(errno)));
      }
      return false;
    }
    if (::mkdir(dirEnc.constData(), 0700) != 0 || ::chmod(dirEnc.constData(), 0700) != 0) {
      if (error) {
        *error = QStringLiteral("cannot create private 0700 Tor profile directory %1: %2")
                     .arg(config.profileDirectory, QString::fromLocal8Bit(std::strerror(errno)));
      }
      return false;
    }
    if (::lstat(dirEnc.constData(), &dst) != 0) {
      if (error) *error = QStringLiteral("cannot verify newly created Tor profile directory");
      return false;
    }
  }
  if (!S_ISDIR(dst.st_mode) || dst.st_uid != ::getuid() || (dst.st_mode & 0777) != 0700) {
    if (error) {
      *error = QStringLiteral("Tor profile directory must be an operator-owned 0700 directory (symlink refused): %1")
                   .arg(config.profileDirectory);
    }
    return false;
  }

  const QString userJsPath = config.profileDirectory + QStringLiteral("/user.js");
  struct stat existing {};
  if (::lstat(QFile::encodeName(userJsPath).constData(), &existing) == 0) {
    if (!S_ISREG(existing.st_mode) || existing.st_uid != ::getuid() || existing.st_nlink != 1) {
      if (error) *error = QStringLiteral("refusing to overwrite unsafe or symlinked Tor user.js: %1").arg(userJsPath);
      return false;
    }
  }

  const quint64 nonce = QRandomGenerator::system()->generate64();
  const QString tmpPath =
      QStringLiteral("%1/.user.js-tmp-%2").arg(config.profileDirectory, QString::number(nonce, 16));
  const QByteArray tmpEnc = QFile::encodeName(tmpPath);
  const QByteArray destEnc = QFile::encodeName(userJsPath);

  const int fd = ::open(tmpEnc.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    if (error) *error = QStringLiteral("failed to create temporary Tor user.js");
    return false;
  }
  bool ok = false;
  struct stat fst {};
  if (::fstat(fd, &fst) == 0 && S_ISREG(fst.st_mode) && fst.st_uid == ::getuid() && fst.st_nlink == 1) {
    ::fchmod(fd, 0600);
    ok = writeAllFsync(fd, *js);
  }
  const bool closed = (::close(fd) == 0);
  if (!ok || !closed) {
    ::unlink(tmpEnc.constData());
    if (error) *error = QStringLiteral("failed to write and fsync Tor user.js");
    return false;
  }
  if (::rename(tmpEnc.constData(), destEnc.constData()) != 0) {
    ::unlink(tmpEnc.constData());
    if (error) *error = QStringLiteral("failed to atomically install Tor user.js");
    return false;
  }
  if (!fsyncDirectory(config.profileDirectory)) {
    if (error) *error = QStringLiteral("failed to fsync Tor profile directory");
    return false;
  }
  return true;
}

}  // namespace dalinira::tor
