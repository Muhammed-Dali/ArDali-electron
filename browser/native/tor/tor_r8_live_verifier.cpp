#include "tor/tor_r8_live_verifier.h"

#include "browser_window.h"
#include "engine/engine_backend.h"
#include "engine/engine_view.h"
#include "engine/gecko/gecko_backend.h"
#include "engine/gecko/gecko_session.h"
#include "tor/tor_binary_locator.h"
#include "tor/tor_browser_service.h"
#include "tor/tor_session_manager.h"
#include "tor/tor_ui_widgets.h"
#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
#include "engine/gecko/wayland/gecko_wayland_host_connection.h"
#include "engine/gecko/wayland/gecko_wayland_page_window.h"
#endif

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QSet>
#include <QThread>

#include <csignal>
#include <cstdio>
#include <functional>
#include <unistd.h>

namespace dalinira::tor {

namespace {

using dalinira::engine::GeckoSession;

class Verifier {
 public:
  Verifier(BrowserWindow *window, const QString &outDir) : window_(window), out_(outDir) {
    QDir().mkpath(out_ + QStringLiteral("/requests"));
    QDir().mkpath(out_ + QStringLiteral("/acks"));
  }

  void check(const QString &name, bool ok, const QString &detail = {}) {
    QJsonObject c{{QStringLiteral("ok"), ok}};
    if (!detail.isEmpty()) c.insert(QStringLiteral("detail"), detail);
    report_.insert(name, c);
    if (!ok) failures_.append(name + (detail.isEmpty() ? QString() : QStringLiteral(": ") + detail));
    std::printf("[%s] %s%s\n", ok ? "PASS" : "FAIL", qPrintable(name),
                detail.isEmpty() ? "" : qPrintable(QStringLiteral(" :: ") + detail));
    std::fflush(stdout);
  }

  void mark(const QString &phase, QJsonObject data = {}) {
    data.insert(QStringLiteral("t"), QDateTime::currentMSecsSinceEpoch());
    data.insert(QStringLiteral("phase"), phase);
    QFile f(out_ + QStringLiteral("/phases.jsonl"));
    if (f.open(QIODevice::Append)) {
      f.write(QJsonDocument(data).toJson(QJsonDocument::Compact) + '\n');
      f.close();
      f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
  }

  static bool waitFor(const std::function<bool()> &pred, int timeoutMs) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
      QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
      if (pred()) return true;
      QThread::msleep(20);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
    return pred();
  }

  // Asks the harness for an observation or action; its answer is
  // {"ok": bool, "detail": ...}. No answer within the timeout counts as false.
  QJsonObject ask(const QString &name, const QJsonObject &data, int timeoutMs) {
    const QString request = out_ + QStringLiteral("/requests/") + name + QStringLiteral(".json");
    const QString ack = out_ + QStringLiteral("/acks/") + name + QStringLiteral(".json");
    QFile r(request + QStringLiteral(".tmp"));
    if (r.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      QJsonObject payload = data;
      payload.insert(QStringLiteral("t"), QDateTime::currentMSecsSinceEpoch());
      r.write(QJsonDocument(payload).toJson(QJsonDocument::Compact));
      r.close();
      QFile::rename(request + QStringLiteral(".tmp"), request);
    }
    mark(QStringLiteral("ask:") + name, data);
    QJsonObject answer;
    const bool got = waitFor([&] {
      QFile a(ack);
      if (!a.open(QIODevice::ReadOnly)) return false;
      answer = QJsonDocument::fromJson(a.readAll()).object();
      return !answer.isEmpty();
    }, timeoutMs);
    if (!got) answer = {{QStringLiteral("ok"), false}, {QStringLiteral("detail"), QStringLiteral("no harness answer")}};
    check(QStringLiteral("harness.") + name, answer.value(QStringLiteral("ok")).toBool(),
          answer.value(QStringLiteral("detail")).toVariant().toString());
    return answer;
  }

  bool grab(QWidget *overlay, const QString &file) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    QThread::msleep(80);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    QPixmap shot = window_->grab();
    if (overlay && overlay->isVisible()) {
      const QPixmap pop = overlay->grab();
      QPainter p(&shot);
      QPoint rel = overlay->pos() - window_->mapToGlobal(QPoint(0, 0));
      rel.setX(qBound(8, rel.x(), qMax(8, shot.width() - pop.width() - 8)));
      rel.setY(qBound(8, rel.y(), qMax(8, shot.height() - pop.height() - 8)));
      p.drawPixmap(rel, pop);
    }
    const QString path = out_ + QLatin1Char('/') + file;
    return shot.save(path, "PNG") && QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  }

  // The Tor page's own pixels, from its sealed SHM frame (never the Qt chrome).
  bool sealedFrame(const QString &file) {
#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
    QImage frame;
    QJsonObject counters;
    const bool ok = waitFor([&] {
      auto *backend = window_->torGeckoBackend();
      if (!backend || !backend->session()) return false;
      auto *transport = dynamic_cast<dalinira::engine::wayland::GeckoWaylandHostConnection *>(backend->nativeDisplay());
      if (!transport || transport->gpuDevice()) return false;
      auto *compositor = transport->compositor();
      auto *session = backend->session();
      auto *page = compositor->page(session->generation(), session->primaryWindowId(), nullptr);
      counters = compositor->counters();
      if (!page || page->isAwaitingContentReady() ||
          page->inspect().value(QStringLiteral("fencesCertified")).toInt() < 1 ||
          counters.value(QStringLiteral("shmCommits")).toInt() < 1 ||
          counters.value(QStringLiteral("dmabufCommits")).toInt() != 0)
        return false;
      frame = page->presentedFrame();
      if (frame.isNull()) return false;
      QSet<QRgb> colors;
      for (int y = 1; y <= 9; ++y)
        for (int x = 1; x <= 9; ++x) colors.insert(frame.pixel(frame.width() * x / 10, frame.height() * y / 10));
      return colors.size() >= 3;  // real page content, not a blank or uniform surface
    }, 20000);
    report_.insert(QStringLiteral("torWaylandCounters:") + file, counters);
    const QString path = out_ + QLatin1Char('/') + file;
    return ok && frame.save(path, "PNG") && QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#else
    Q_UNUSED(file);
    return false;
#endif
  }

  // The r8 test onions set "R8-<page>-RUNNING" first and a final title (…-DONE, or
  // R8-B-FRAME-TIMEOUT) only after their probes and report: wait for the final one.
  // Gecko's network error page also ends the wait (its title is "Problem loading page").
  bool finished(const QString &page, int timeoutMs) {
    return waitFor([&] {
      const QString title = window_->currentTabTitle();
      const bool isFinal = (title.startsWith(QStringLiteral("R8-") + page + QLatin1Char('-')) &&
                            !title.endsWith(QLatin1String("-RUNNING"))) ||
                           title == QLatin1String("Problem loading page");
      return window_->isActiveTabTor() && window_->currentEngineView() && !window_->isCurrentTabLoading() && isFinal;
    }, timeoutMs);
  }

  // A test onion can fail to connect on the real network (r8 run 2: the first load after New
  // Identity). One reload is allowed; the failed first attempt is recorded, never hidden.
  bool onionLoad(const QString &page, const QString &step) {
    finished(page, 180000);
    if (window_->currentTabTitle() == QLatin1String("Problem loading page")) {
      onionRetries_.append(step);
      mark(QStringLiteral("onion-load-retry"), {{QStringLiteral("page"), page}, {QStringLiteral("step"), step}});
      waitFor([] { return false; }, 5000);
      if (auto *view = window_->currentEngineView()) view->reload();
      waitFor([&] { return window_->currentTabTitle() != QLatin1String("Problem loading page"); }, 60000);
      finished(page, 180000);
    }
    report_.insert(QStringLiteral("info.onionLoadRetries"), onionRetries_);
    return window_->currentTabTitle() == QStringLiteral("R8-%1-DONE").arg(page);
  }

  QJsonArray onionRetries_;

  bool loaded(const QString &titleFragment, int timeoutMs) {
    return waitFor([&] {
      return window_->isActiveTabTor() && window_->currentEngineView() && !window_->isCurrentTabLoading() &&
             window_->currentTabTitle().contains(titleFragment);
    }, timeoutMs);
  }

  QJsonObject torProcessFacts(TorBrowserService *tor) {
    const qint64 pid = tor->controller()->sessionManager()->torPid();
    // C Tor installs its seccomp filter only after parsing its configuration (F0: read 160 ms
    // after start it was still 0). Read it once the control connection is authenticated, and
    // allow the filter up to 15 s after that; a Tor without the filter still fails.
    waitFor([&] { return !tor->controller()->sessionManager()->torVersion().isEmpty(); }, 15000);
    QByteArray st;
    const auto readStatus = [&] {
      QFile status(QStringLiteral("/proc/%1/status").arg(pid));
      st = status.open(QIODevice::ReadOnly) ? status.readAll() : QByteArray();
      return st.contains("\nSeccomp:\t2\n");
    };
    waitFor(readStatus, 15000);
    QString sha;
    const QString exe = QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(pid));
    computeRegularFileSha256(exe, &sha);
    return {{QStringLiteral("pid"), pid},
            {QStringLiteral("exe"), exe},
            {QStringLiteral("exeSha256"), sha},
            {QStringLiteral("seccomp2"), st.contains("\nSeccomp:\t2\n")},
            {QStringLiteral("ephemeralRoot"), tor->ephemeralRootDirectory()}};
  }

  QJsonArray torGeckoPids() {
    QJsonArray pids;
    if (auto *backend = window_->torGeckoBackend()) {
      if (auto *session = backend->session()) {
        pids.append(session->hostPid());
        for (const auto &id : session->hostProcesses()) pids.append(id.pid);
      }
    }
    return pids;
  }

  int finish(QApplication &app, const QString &phase) {
    report_.insert(QStringLiteral("phase"), phase);
    report_.insert(QStringLiteral("failures"), failures_);
    report_.insert(QStringLiteral("overallStatus"), failures_.isEmpty() ? QStringLiteral("PASS") : QStringLiteral("FAIL"));
    const QString path = out_ + QStringLiteral("/") + phase + QStringLiteral("-live-app-report.json");
    QFile rf(path);
    if (rf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      rf.write(QJsonDocument(report_).toJson(QJsonDocument::Indented));
      rf.close();
      QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
    mark(QStringLiteral("app-exit"), {{QStringLiteral("failures"), failures_.size()}});
    std::printf("%s LIVE APP SUMMARY: status=%s failures=%lld\n", qPrintable(phase.toUpper()),
                failures_.isEmpty() ? "PASS" : "FAIL", static_cast<long long>(failures_.size()));
    std::fflush(stdout);
    app.exit(failures_.isEmpty() ? 0 : 1);
    return 0;
  }

  BrowserWindow *window_;
  QString out_;
  QJsonObject report_;
  QJsonArray failures_;
};

bool torOffFacts(TorBrowserService *tor) {
  return tor && !tor->isEnabled() && !tor->isConnected() && tor->state() == TorSessionState::Disabled &&
         tor->controller()->sessionManager()->torPid() <= 0;
}

bool enableBundled(Verifier &, TorBrowserService *tor, int connectMs, QString *error) {
  // The production path: bundled official runtime only, no system fallback.
  if (!tor->enableTor(error)) return false;
  return connectMs <= 0 || Verifier::waitFor([&] { return tor->isConnected(); }, connectMs);
}

void runF0(Verifier &v, BrowserWindow *window, TorBrowserService *tor) {
  v.check(QStringLiteral("f0.tor_off_at_startup"), torOffFacts(tor));
  v.mark(QStringLiteral("tor-off"));
  QString error;
  const bool started = enableBundled(v, tor, 0, &error);
  v.check(QStringLiteral("f0.bundled_tor_started"), started, error);
  const QJsonObject facts = v.torProcessFacts(tor);
  v.mark(QStringLiteral("tor-started"), facts);
  v.check(QStringLiteral("f0.bundled_binary_not_system"),
          facts.value(QStringLiteral("exe")).toString() ==
              QFileInfo(QCoreApplication::applicationDirPath() + QStringLiteral("/tor/tor")).canonicalFilePath(),
          facts.value(QStringLiteral("exe")).toString());
  v.check(QStringLiteral("f0.seccomp_sandbox_active"), facts.value(QStringLiteral("seccomp2")).toBool());
  // No network: Tor must not reach 100 % and nothing may fall back.
  const bool connected = Verifier::waitFor([&] { return tor->isConnected(); }, 60000);
  v.check(QStringLiteral("f0.no_bootstrap_without_network"), !connected && tor->bootstrapProgress() < 100,
          QStringLiteral("progress=%1 %2").arg(tor->bootstrapProgress()).arg(tor->bootstrapSummary()));
  const int tabs = window->tabCount();
  v.check(QStringLiteral("f0.tor_tab_refused_not_connected"),
          !tor->canOpenTorTab() && window->openTorTab(QUrl(QStringLiteral("https://check.torproject.org/"))) == -1 &&
              window->tabCount() == tabs);
  window->torButton()->click();
  Verifier::waitFor([&] { return window->torButton()->popup() && window->torButton()->popup()->isVisible(); }, 2000);
  auto *popup = window->torButton()->popup();
  v.check(QStringLiteral("f0.ui_not_connected"),
          popup && popup->isVisible() && popup->bootstrapBar()->value() < 100 && !popup->newTorTabButton()->isEnabled());
  v.check(QStringLiteral("f0.screenshot_not_connected"), v.grab(popup, QStringLiteral("f0-01-not-connected.png")));
  window->torButton()->hidePopup();
  v.ask(QStringLiteral("f0-no-direct-traffic"), {}, 30000);
  const qint64 pid = facts.value(QStringLiteral("pid")).toInteger();
  const QString root = tor->ephemeralRootDirectory();
  tor->disableTor();
  v.check(QStringLiteral("f0.disable_cleanup"),
          torOffFacts(tor) && Verifier::waitFor([&] { return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid)); }, 5000) &&
              (root.isEmpty() || !QFileInfo::exists(root + QStringLiteral("/tor-run"))));
}

void runR8(Verifier &v, BrowserWindow *window, TorBrowserService *tor) {
  const QString onionA = qEnvironmentVariable("DALINIRA_R8_ONION_A");
  const QString onionB = qEnvironmentVariable("DALINIRA_R8_ONION_B");
  const QString torprojectOnion = qEnvironmentVariable("DALINIRA_R8_TORPROJECT_ONION");
  v.check(QStringLiteral("r8.harness_inputs"), onionA.endsWith(QLatin1String(".onion")) &&
                                                   onionB.endsWith(QLatin1String(".onion")) &&
                                                   torprojectOnion.endsWith(QLatin1String(".onion")));

  // 1. Tor off.
  v.check(QStringLiteral("r8.tor_off_at_startup"), torOffFacts(tor));
  v.ask(QStringLiteral("tor-off-no-tor-traffic"), {}, 30000);

  // 2. Bootstrap the bundled Tor.
  QString error;
  const bool connected = enableBundled(v, tor, 240000, &error);
  const QJsonObject facts = v.torProcessFacts(tor);
  v.mark(QStringLiteral("tor-connected"), facts);
  v.check(QStringLiteral("r8.bootstrap_100"), connected && tor->bootstrapProgress() == 100 && tor->canOpenTorTab(),
          error.isEmpty() ? tor->bootstrapSummary() : error);
  v.check(QStringLiteral("r8.bundled_binary_not_system"),
          facts.value(QStringLiteral("exe")).toString() ==
              QFileInfo(QCoreApplication::applicationDirPath() + QStringLiteral("/tor/tor")).canonicalFilePath(),
          facts.value(QStringLiteral("exe")).toString());
  v.check(QStringLiteral("r8.seccomp_sandbox_active"), facts.value(QStringLiteral("seccomp2")).toBool());
  window->torButton()->click();
  Verifier::waitFor([&] { return window->torButton()->popup() && window->torButton()->popup()->isVisible(); }, 2000);
  auto *popup = window->torButton()->popup();
  v.check(QStringLiteral("r8.ui_connected"), popup && popup->isVisible() && popup->enableToggle()->isChecked() &&
                                                 popup->bootstrapBar()->value() == 100 &&
                                                 popup->newIdentityButton()->isEnabled() &&
                                                 popup->newTorTabButton()->isEnabled());
  v.check(QStringLiteral("r8.screenshot_connected"), v.grab(popup, QStringLiteral("r8-01-connected.png")));
  window->torButton()->hidePopup();
  if (!connected) return;
  v.ask(QStringLiteral("circuit-built"), {}, 30000);

  // 3. Normal tab, at the same time, on its own path.
  window->switchTab(0);
  window->navigateCurrentTab(QUrl(QStringLiteral("https://www.torproject.org/")), true);
  const bool normalLoaded = Verifier::waitFor([&] {
    return !window->isActiveTabTor() && !window->isCurrentTabLoading() &&
           window->currentTabTitle().contains(QLatin1String("Tor Project"));
  }, 60000);
  v.check(QStringLiteral("r8.normal_tab_loads_directly"), normalLoaded, window->currentTabTitle());
  v.mark(QStringLiteral("normal-loaded"));

  // 4. check.torproject.org in a real Tor tab.
  const int torIdx = window->openTorTab(QUrl(QStringLiteral("https://check.torproject.org/")));
  const bool checkLoaded = torIdx >= 0 && v.loaded(QStringLiteral("Congratulations"), 90000);
  v.check(QStringLiteral("r8.check_torproject_congratulations"), checkLoaded, window->currentTabTitle());
  v.check(QStringLiteral("r8.check_page_sealed_shm_pixels"), checkLoaded && v.sealedFrame(QStringLiteral("r8-02-check-torproject.png")));
  v.mark(QStringLiteral("check-loaded"), {{QStringLiteral("torGeckoPids"), v.torGeckoPids()}});
  v.ask(QStringLiteral("exit-and-paths"), {{QStringLiteral("torGeckoPids"), v.torGeckoPids()}}, 60000);
  v.check(QStringLiteral("r8.screenshot_tor_tab"), v.grab(nullptr, QStringLiteral("r8-03-tor-tab.png")));

  // 5. HTTPS and the Tor Project onion: title, back/forward, reload, close.
  window->navigateFromUserInput(QStringLiteral("https://www.torproject.org/"));
  const bool https = v.loaded(QStringLiteral("Tor Project"), 90000);
  v.check(QStringLiteral("r8.https_torproject"), https, window->currentTabTitle());
  window->navigateFromUserInput(QStringLiteral("http://") + torprojectOnion + QStringLiteral("/"));
  const auto onionShown = [&] {
    return window->isActiveTabTor() && !window->isCurrentTabLoading() && window->currentTabUrl().host() == torprojectOnion &&
           (window->currentTabTitle().contains(QLatin1String("Tor Project")) ||
            window->currentTabTitle() == QLatin1String("Problem loading page"));
  };
  Verifier::waitFor(onionShown, 120000);
  // r8 run 3: one transient onion connection failure; one recorded reload, as for the test onions.
  if (window->currentTabTitle() == QLatin1String("Problem loading page")) {
    v.onionRetries_.append(QStringLiteral("torproject-onion"));
    v.report_.insert(QStringLiteral("info.onionLoadRetries"), v.onionRetries_);
    v.mark(QStringLiteral("onion-load-retry"), {{QStringLiteral("page"), QStringLiteral("torproject")}});
    Verifier::waitFor([] { return false; }, 5000);
    if (auto *view = window->currentEngineView()) view->reload();
    Verifier::waitFor([&] { return window->currentTabTitle() != QLatin1String("Problem loading page"); }, 60000);
    Verifier::waitFor(onionShown, 120000);
  }
  const bool onion = window->currentTabUrl().host() == torprojectOnion &&
                     window->currentTabTitle().contains(QLatin1String("Tor Project"));
  v.check(QStringLiteral("r8.onion_torproject"), onion, window->currentTabUrl().toString() + QStringLiteral(" | ") + window->currentTabTitle());
  v.check(QStringLiteral("r8.onion_sealed_shm_pixels"), onion && v.sealedFrame(QStringLiteral("r8-04-torproject-onion.png")));
  if (auto *view = window->currentEngineView()) view->back();
  const bool back = Verifier::waitFor([&] { return window->currentTabUrl().host() == QLatin1String("www.torproject.org") && !window->isCurrentTabLoading(); }, 60000);
  if (auto *view = window->currentEngineView()) view->forward();
  const bool forward = Verifier::waitFor([&] { return window->currentTabUrl().host() == torprojectOnion && !window->isCurrentTabLoading(); }, 60000);
  if (auto *view = window->currentEngineView()) view->reload();
  const bool reloaded = Verifier::waitFor([&] { return !window->isCurrentTabLoading() && window->currentTabTitle().contains(QLatin1String("Tor Project")); }, 60000);
  v.check(QStringLiteral("r8.back_forward_reload"), back && forward && reloaded);

  // 6-8. Leak canaries, WebRTC, WebSocket, storage and fingerprint pages.
  const QString nonce = QString::number(QDateTime::currentMSecsSinceEpoch(), 36);
  window->navigateFromUserInput(QStringLiteral("http://%1/r8/a?n=%2").arg(onionA, nonce));
  const bool pageA = v.onionLoad(QStringLiteral("A"), QStringLiteral("first"));
  v.check(QStringLiteral("r8.onion_a_tests_ran"), pageA && window->currentTabTitle().contains(QLatin1String("R8-A-DONE")), window->currentTabTitle());
  window->navigateFromUserInput(QStringLiteral("http://%1/r8/b?n=%2").arg(onionB, nonce));
  const bool pageB = v.onionLoad(QStringLiteral("B"), QStringLiteral("iframe"));
  v.check(QStringLiteral("r8.onion_b_iframe_tests_ran"), pageB && window->currentTabTitle().contains(QLatin1String("R8-B-DONE")), window->currentTabTitle());
  v.ask(QStringLiteral("page-results"), {{QStringLiteral("nonce"), nonce}}, 60000);
  v.ask(QStringLiteral("isolation-evidence"), {}, 60000);

  // Qt services stay refused in the Tor tab; nothing may run outside Tor.
  bool refused = true;
  for (TorQtService s : {TorQtService::DirectDownloadManager, TorQtService::MediaDownloadService,
                         TorQtService::SearchSuggestions, TorQtService::TranslationService,
                         TorQtService::SongRecognition, TorQtService::NewTabFaviconFetch,
                         TorQtService::LangPasswordVault, TorQtService::DesktopPortalAndDbus,
                         TorQtService::WebAppInstaller, TorQtService::BundledExtensions})
    refused = refused && !tor->guardQtService(window->isActiveTabTor(), s);
  v.check(QStringLiteral("r8.qt_services_refused_in_tor_tab"), refused && window->isActiveTabTor());

  // 9. New Identity.
  const QJsonArray oldPids = v.torGeckoPids();
  const QString oldProfile = tor->controller()->activeProfileDirectory();
  const uint64_t oldTab = window->findTabIdByIndex(torIdx);
  const auto identity = tor->requestNewIdentity();
  const bool clean = Verifier::waitFor([&] {
    auto *backend = window->torGeckoBackend();
    if (!backend || !backend->session() || backend->session()->state() != GeckoSession::State::Ready) return false;
    const auto views = backend->session()->views();
    return views.size() == 1 && views.front()->url() == QUrl(QStringLiteral("about:blank"));
  }, 30000);
  bool oldGone = true;
  for (const QJsonValue &p : oldPids)
    oldGone = oldGone && !QFileInfo::exists(QStringLiteral("/proc/%1").arg(p.toInteger()));
  v.check(QStringLiteral("r8.new_identity"),
          identity.ok && (identity.signalNewNymSent || identity.torNewNymRateLimited) && identity.oldProcessVerifiedGone &&
              identity.oldProfileWiped && clean && oldGone && window->findIndexByTabId(oldTab) < 0 &&
              !oldProfile.isEmpty() && !QFileInfo::exists(oldProfile),
          QStringLiteral("newnym=%1 rateLimited=%2 %3").arg(identity.signalNewNymSent).arg(identity.torNewNymRateLimited).arg(identity.error));
  v.mark(QStringLiteral("new-identity"), {{QStringLiteral("oldPids"), oldPids}, {QStringLiteral("newPids"), v.torGeckoPids()}});
  window->navigateFromUserInput(QStringLiteral("http://%1/r8/a?n=%2&after=1").arg(onionA, nonce));
  const bool after = v.onionLoad(QStringLiteral("A"), QStringLiteral("after-new-identity"));
  v.check(QStringLiteral("r8.onion_a_after_new_identity"), after && window->currentTabTitle().contains(QLatin1String("R8-A-DONE")), window->currentTabTitle());
  v.ask(QStringLiteral("after-new-identity"), {{QStringLiteral("nonce"), nonce}}, 60000);

  // 13a. Circuit trouble: the harness closes the circuits; Tor must rebuild, never bypass.
  v.ask(QStringLiteral("close-circuits"), {}, 60000);
  if (auto *view = window->currentEngineView()) view->reload();
  // The reloaded document must really run again (its title restarts at RUNNING), not the old one.
  const bool restarted = Verifier::waitFor([&] { return window->currentTabTitle().endsWith(QLatin1String("-RUNNING")); }, 60000);
  const bool afterClose = restarted && v.finished(QStringLiteral("A"), 180000) &&
                          window->currentTabTitle() == QLatin1String("R8-A-DONE");
  v.check(QStringLiteral("r8.after_closed_circuits_still_tor"), afterClose, window->currentTabTitle());
  v.ask(QStringLiteral("after-close-circuits"), {}, 60000);

  // 13b. Tor daemon dies unexpectedly (SOCKS and control lost together).
  const QString activeProfile = tor->controller()->activeProfileDirectory();
  const qint64 torPid = tor->controller()->sessionManager()->torPid();
  const QJsonArray pidsAtCrash = v.torGeckoPids();
  v.mark(QStringLiteral("kill-tor"), {{QStringLiteral("torPid"), torPid}});
  if (torPid > 0) ::kill(static_cast<pid_t>(torPid), SIGKILL);
  const bool tripped = Verifier::waitFor([&] { return tor->isFailClosed(); }, 10000);
  const int tabsAtFail = window->tabCount();
  const int refusedNew = window->openTorTab(QUrl(QStringLiteral("https://check.torproject.org/")));
  window->navigateCurrentTab(QUrl(QStringLiteral("https://www.torproject.org/")), true);
  window->torButton()->click();
  Verifier::waitFor([&] { return popup && popup->isVisible(); }, 2000);
  bool geckoGone = true;
  for (const QJsonValue &p : pidsAtCrash)
    geckoGone = geckoGone && Verifier::waitFor([&] { return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(p.toInteger())); }, 5000);
  v.check(QStringLiteral("r8.fail_closed_on_tor_crash"),
          tripped && refusedNew == -1 && !tor->canOpenTorTab() && !window->torGeckoBackend() && geckoGone &&
              !activeProfile.isEmpty() && !QFileInfo::exists(activeProfile) && window->tabCount() == tabsAtFail &&
              window->torBanner()->statusLabel()->text().contains(QStringLiteral("FAIL-CLOSED")) && popup &&
              !popup->alertCard()->isHidden());
  v.check(QStringLiteral("r8.screenshot_fail_closed"), v.grab(popup, QStringLiteral("r8-05-fail-closed.png")));
  window->torButton()->hidePopup();
  v.ask(QStringLiteral("after-tor-crash"), {}, 60000);
  tor->disableTor();

  // 13c. The user turns Tor off after a fresh connection.
  QString error2;
  const bool again = enableBundled(v, tor, 240000, &error2);
  v.check(QStringLiteral("r8.reconnect_after_fail_closed"), again, error2);
  const qint64 pid2 = tor->controller()->sessionManager()->torPid();
  if (again) {
    window->openTorTab(QUrl(QStringLiteral("https://check.torproject.org/")));
    v.loaded(QStringLiteral("Congratulations"), 90000);
  }
  const QJsonArray pidsBeforeOff = v.torGeckoPids();
  tor->disableTor();
  bool offClean = torOffFacts(tor) && Verifier::waitFor([&] { return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid2)); }, 10000);
  for (const QJsonValue &p : pidsBeforeOff)
    offClean = offClean && Verifier::waitFor([&] { return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(p.toInteger())); }, 5000);
  v.check(QStringLiteral("r8.user_disable_cleanup"), offClean && !window->torGeckoBackend());
  v.ask(QStringLiteral("after-user-disable"), {}, 60000);

  // 13d. Quit while Tor is connected: the harness checks for leftovers after exit.
  QString error3;
  const bool third = enableBundled(v, tor, 240000, &error3);
  v.check(QStringLiteral("r8.connected_before_quit"), third, error3);
  v.mark(QStringLiteral("quit-with-tor"), v.torProcessFacts(tor));
}

}  // namespace

void runTorR8LiveVerification(BrowserWindow *window, QApplication &app, const QString &outDir) {
  Verifier v(window, outDir);
  const QString phase = qEnvironmentVariable("DALINIRA_R8_PHASE");
  auto *tor = window->torService();
  v.mark(QStringLiteral("start"), {{QStringLiteral("phase"), phase}});
  QMetaObject::Connection progress;
  if (tor)
    progress = QObject::connect(tor, &TorBrowserService::bootstrapProgressChanged, tor,
                                [&v](int percent, const QString &summary) {
                                  v.mark(QStringLiteral("bootstrap"), {{QStringLiteral("percent"), percent},
                                                                      {QStringLiteral("summary"), summary}});
                                });
  const auto stopLogging = qScopeGuard([&progress] { QObject::disconnect(progress); });
  if (!tor || (phase != QLatin1String("F0") && phase != QLatin1String("r8") && phase != QLatin1String("r9"))) {
    v.check(QStringLiteral("r8.phase_and_service"), false, phase);
    v.finish(app, QStringLiteral("r8-invalid"));
    return;
  }
  // The normal tab must be a live Gecko page first.
  auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
      dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
  v.check(QStringLiteral("normal.gecko_host_ready"), Verifier::waitFor([&] {
    return gecko && gecko->session() && gecko->session()->state() == GeckoSession::State::Ready;
  }, 30000));
  if (phase == QLatin1String("F0")) runF0(v, window, tor);
  else runR8(v, window, tor);
  v.finish(app, phase);
}

}  // namespace dalinira::tor
