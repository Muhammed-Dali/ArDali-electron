#pragma once

#include "tor/tor_binary_locator.h"
#include "tor/tor_gecko_controller.h"
#include "tor/tor_ipc_guard.h"
#include "tor/tor_session_manager.h"

#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

namespace dalinira::tor {

// DaliNira Qt service integrating `dalinira-tor-core` cleanly with the browser UI
// and Qt service guards.
//
// Invariants:
//   - Tor is OFF by default (`enabledByDefault() == false`): constructing this
//     service starts ZERO Tor processes, ZERO timers, ZERO bootstrap traffic,
//     and ZERO temporary directories.
//   - Never falls back to direct internet (`directFallbackAllowed() == false`).
//   - Tor Gecko ALWAYS uses software WebRender (`torEnableGpu() == false`),
//     preserving normal DaliNira GPU acceleration untouched.
//   - Normal DaliNira profile, Lang password vault, and uBlock Origin remain
//     strictly isolated and untouched.
//   - Does NOT claim Tor Browser-equivalent anonymity.
class TorBrowserService final : public QObject {
  Q_OBJECT

 public:
  struct EnableOptions {
    TorBinaryLocatorOptions binaryOptions;
    // Base runtime directory for ephemeral Tor daemon + profile state.
    // If empty, allocated under private 0700 `/tmp/dalinira-tor-<uid>-<nonce>`.
    QString ephemeralRootDirectory;
    QStringList forbiddenNormalDirectories;
    // Offline-safe default for tests/verification; real network requires explicit false.
    bool disableNetwork = false;
    bool allowTestEnv = false;
    bool offlinePageFixture = false;
    QMap<QString, QString> testEnvironment;
    std::function<bool(QString *reason)> isolationProbe;
  };

  explicit TorBrowserService(QObject *parent = nullptr);
  ~TorBrowserService() override;

  static constexpr bool enabledByDefault() { return false; }
  static constexpr bool directFallbackAllowed() { return false; }
  static constexpr bool torEnableGpu() { return false; }
  static constexpr bool torBundledExtensionsEnabled() { return false; }

  // Honest user-facing anonymity notice (never claims Tor Browser equivalence).
  static QString honestAnonymityNotice();
  static QString localizedStateLabel(TorSessionState state);

  TorSessionState state() const { return controller_.sessionManager()->state(); }
  bool isEnabled() const;
  bool isConnected() const { return controller_.isTorConnected(); }
  bool canOpenTorTab() const;
  int bootstrapProgress() const { return controller_.sessionManager()->bootstrapProgress(); }
  QString bootstrapSummary() const { return controller_.sessionManager()->bootstrapSummary(); }
  QString lastError() const { return lastError_; }
  QString failClosedReason() const { return failClosedReason_; }
  bool isFailClosed() const { return state() == TorSessionState::Failed; }
  quint64 identityGeneration() const { return controller_.identityGeneration(); }
  bool lastNewNymRateLimited() const { return lastNewNymRateLimited_; }
  QString verifiedSocksSocketPath() const { return controller_.sessionManager()->verifiedSocksSocketPath(); }
  QString ephemeralRootDirectory() const { return ephemeralRoot_; }
  bool offlinePageFixture() const { return offlinePageFixture_; }
  TorBinaryResolution lastBinaryResolution() const { return lastBinaryResolution_; }

  TorGeckoController *controller() { return &controller_; }
  const TorGeckoController *controller() const { return &controller_; }

  // Explicitly enables Tor (resolves verified binary, checks kernel user/net
  // namespace isolation fail-closed, creates private 0700 ephemeral dirs,
  // starts C Tor daemon).
  bool enableTor(const EnableOptions &options, QString *error = nullptr);
  bool enableTor(QString *error = nullptr);

  // Non-empty when this process cannot present Tor tabs (Qt is not on a native
  // Wayland connection): enableTor then refuses before any Tor process starts.
  void setTorTabsUnavailableReason(const QString &reason) { torTabsUnavailableReason_ = reason; }
  QString torTabsUnavailableReason() const { return torTabsUnavailableReason_; }

  // Disables Tor cleanly: stops Tor Gecko + C Tor, wipes ephemeral runtime and
  // profile directories, clears progress/error state, leaves 0 Tor processes.
  void disableTor();

  // Requests a full New Identity (terminates old jailed Tor Gecko + verifies
  // ESRCH, wipes old ephemeral profile, sends SIGNAL NEWNYM over SAFECOOKIE,
  // rotates identity generation & nonce, prepares fresh 0700 profile).
  TorGeckoController::NewIdentityResult requestNewIdentity(const QStringList &forbiddenNormalDirs = {},
                                                           QString *error = nullptr);

  // Real Qt service / IPC isolation checks (delegating to TorIpcGuard).
  bool guardQtService(bool isTorTab, TorQtService service, QString *reason = nullptr) const;
  TorIpcDecision guardInboundGeckoIpc(bool isTorTab, const QJsonObject &message) const;
  TorIpcDecision guardOutboundGeckoCommand(bool isTorTab, const QJsonObject &command) const;

 signals:
  void stateChanged(dalinira::tor::TorSessionState next, dalinira::tor::TorSessionState previous);
  void bootstrapProgressChanged(int percent, const QString &summary);
  void failClosedNotified(const QString &reason);
  void errorOccurred(const QString &message);
  void newIdentityCompleted(quint64 newGeneration, bool torNewNymRateLimited);
  void torTabAvailabilityChanged(bool available);

 private:
  void cleanupEphemeralRoot();

  TorGeckoController controller_;
  TorBinaryResolution lastBinaryResolution_;
  QString ephemeralRoot_;
  bool ownsEphemeralRoot_ = false;
  QStringList forbiddenNormalDirs_;
  QString lastError_;
  QString failClosedReason_;
  QString torTabsUnavailableReason_;
  bool lastNewNymRateLimited_ = false;
  bool offlinePageFixture_ = false;
};

}  // namespace dalinira::tor
