#pragma once

#include <QString>

class BrowserWindow;
class QApplication;

namespace dalinira::tor {

// Test-only live verification of Tor mode in the real application, run only by
// the r8 harness (DALINIRA_GUI_NETNS=1 inside its dedicated network namespace;
// main.cpp refuses the flag otherwise). Two phases (DALINIRA_R8_PHASE):
//   F0  real bundled C Tor without any network: bootstrap must fail and nothing
//       may fall back to a direct connection;
//   r8  real Tor network: bootstrap, check.torproject.org, HTTPS and .onion,
//       the harness's test onions (leak canaries, storage isolation), New
//       Identity and fail-closed scenarios.
// The app drives the browser; the harness (outside the app) owns the packet
// capture, the canaries and a read-only Tor control observer. They coordinate
// through <outDir>/requests/<name>.json -> <outDir>/acks/<name>.json, and every
// step is appended to <outDir>/phases.jsonl with a wall-clock timestamp.
void runTorR8LiveVerification(BrowserWindow *window, QApplication &app, const QString &outDir);

}  // namespace dalinira::tor
