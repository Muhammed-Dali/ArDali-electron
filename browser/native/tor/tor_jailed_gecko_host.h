#pragma once

#include "engine/gecko/gecko_host_process.h"
#include "engine/gecko/gecko_session.h"
#include "tor/tor_gecko_profile.h"
#include "tor/tor_network_jail.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

namespace dalinira::tor {

class TorGeckoController;

// The DaliNira Gecko Host of a Tor session, launched inside TorNetworkJail
// (bwrap: no network but the verified Tor SOCKS5 Unix socket, no host D-Bus,
// /run/user, /home or resolv.conf) instead of directly. It keeps the
// GeckoHostProcess contract a GeckoSession relies on:
//  - start() maps the host launch onto the jail: the session's run directory
//    is the jail's run directory, the profile gets DaliNira's hardened Tor
//    user.js (prepareTorGeckoProfile), the IPC directory is bound at
//    /run/dng-ipc and the GRE and gecko-host directories read-only at their
//    own paths;
//  - pid() is the launched sandbox launcher (bwrap), and admitPeer() lets the
//    IPC server accept only a descendant of it (at most kPeerMaxDepth
//    generations) whose executable is exactly the validated GRE `firefox`;
//  - stop() stops the jail and SIGKILLs any verified descendant left.
// Supports Headless and isolated SoftwareWaylandPrototype (private Tor nested
// Wayland compositor, software WebRender + SHM Frame Seal v1, enableGpu=false,
// no /dev/dri). Any X11/GPU display, test input or test extension is refused
// (never silently dropped).
class TorJailedGeckoHost : public dalinira::engine::GeckoHostProcess {
  Q_OBJECT

 public:
  static constexpr int kPeerMaxDepth = 2;

  struct JailSettings {
    QString bwrapBinaryPath = QStringLiteral("/usr/bin/bwrap");
    // The verified Tor SOCKS5 Unix socket on the host side (operator-owned
    // 0600 in an operator-owned 0700 directory).
    QString torSocksSocketPath;
    // Normal DaliNira profile/data directories the jail must never expose.
    QStringList forbiddenNormalDirectories;
    // The Tor profile policy; profileDirectory, jailedSocksSocketPath and
    // updatePolicyFile are filled in by start().
    TorGeckoProfileConfig profile;
    // Tests only: replaces the kernel isolation probe.
    std::function<bool(QString *reason)> isolationProbe;
  };

  struct SessionOptions {
    QStringList forbiddenNormalDirectories;
    TorGeckoProfileConfig profile;
    QString bwrapBinaryPath = QStringLiteral("/usr/bin/bwrap");
    // Tests only: replaces the kernel isolation probe.
    std::function<bool(QString *reason)> isolationProbe;
  };

  explicit TorJailedGeckoHost(JailSettings settings, QObject *parent = nullptr);
  ~TorJailedGeckoHost() override;

  // Jail settings for the controller's live Tor session: refused unless Tor is
  // Connected with a verified SOCKS5 socket.
  static bool settingsFromController(const TorGeckoController &controller,
                                     const QStringList &forbiddenNormalDirectories,
                                     JailSettings *out, QString *error);

  // Starts a jailed headless GeckoSession bound to `controller`: refused unless
  // Tor is Connected with a verified 0600 SOCKS5 socket and no jailed host is
  // running. Registers fail-closed teardown on Tor loss, controller shutdown,
  // and New Identity.
  static bool startSession(TorGeckoController &controller,
                           dalinira::engine::GeckoSession &session,
                           const dalinira::engine::GeckoSession::Config &baseConfig,
                           const SessionOptions &options,
                           QString *error = nullptr,
                           TorJailedGeckoHost **hostOut = nullptr);

  // The jail and profile configuration a launch maps to (no side effects).
  static bool jailConfigFor(const Config &config, const JailSettings &settings,
                            TorNetworkJail::Config *jailOut, TorGeckoProfileConfig *profileOut,
                            QString *profileDirectoryOut, QString *error);

  bool start(const Config &config, QString *error) override;
  qint64 pid() const override { return jailPid_; }
  bool isRunning() const override { return jail_.isRunning(); }
  bool wasSignalled() const override { return signalled_; }
  QList<ProcessId> descendants() const override;
  QJsonObject stop(int graceMs) override;
  void admitPeer(dalinira::engine::GeckoIpcServer &ipc) const override;

  // Everything the jail and the host wrote to stdout/stderr so far.
  QByteArray output() { return jail_.readAllOutput(); }

 private:
  void writeLog();

  JailSettings settings_;
  TorNetworkJail jail_;
  QString executable_;
  QString logFile_;
  qint64 jailPid_ = 0;
  bool signalled_ = false;
};

}  // namespace dalinira::tor
