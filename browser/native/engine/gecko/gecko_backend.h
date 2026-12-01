#pragma once

#include <QHash>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <functional>
#include <list>
#include <memory>
#include <optional>

#include "engine/engine_backend.h"
#include "engine/engine_download_context.h"
#include "engine/gecko/gecko_host_process.h"
#include "engine/gecko/gecko_runtime.h"

class SiteProtectionService;
class TrackerStatsStore;

namespace dalinira::engine {

class GeckoEngineView;
class GeckoRequest;
class GeckoPresentationSurface;
class GeckoSession;
class GeckoSessionView;
class GeckoShortcutRouter;
class GeckoNativeDisplayTransport;

// The experimental Gecko engine: one Gecko host process (GeckoSession) for
// the whole browser, one host tab per GeckoEngineView. With multi-window-v1
// each browser window has its own host display window and native surface
// (GeckoPresentationSurface); without it, one window shows Gecko pages.
// Gecko runs only in the host process.
//
// Storage (<AppData>/gecko): the Gecko profile, kept across launches
// (profile/, private), the launches' run directories (runtime/, private,
// removed when their host stops) and the host's log (0600). The IPC socket and its
// one-shot token live in a private directory of XDG_RUNTIME_DIR.
// Private (ephemeral) views live in private display windows
// (private-windows-v1); without that feature createEphemeralView() refuses.
class GeckoBackend : public EngineBackend {
  Q_OBJECT

 public:
  struct Config {
    GeckoRuntimePaths runtime = GeckoRuntime::developmentPaths();
    QString dataDirectory;  // empty: EngineStorageManager::engineDir(EngineType::Gecko)
    QString ipcRoot;        // empty: XDG_RUNTIME_DIR
    GeckoHostProcess::Display display = GeckoHostProcess::Display::X11;
    std::shared_ptr<GeckoNativeDisplayTransport> nativeDisplay;
    bool testInput = false;  // GeckoHostProcess::Config::testInput (tests only)
    QString testExtensionXpi;  // GeckoHostProcess::Config::testExtensionXpi (tests only)
    QString standardFontsRoot = GeckoRuntime::standardFontsRoot();
    // The caller must start this backend's session with an isolated launcher.
    bool isolated = false;
  };
  // Asks the user whether to discard a page's unsaved changes.
  using DiscardConfirmation = std::function<bool(QWidget *parent, const QString &title)>;

  explicit GeckoBackend(Config config, QObject *parent = nullptr);
  ~GeckoBackend() override;

  EngineType engineType() const override { return EngineType::Gecko; }
  QString name() const override { return QStringLiteral("Gecko"); }
  QString layoutEngine() const override { return QStringLiteral("Gecko"); }
  QString jsEngine() const override { return QStringLiteral("SpiderMonkey"); }
  QString versionString() const override;
  bool supportsCapability(EngineCapability cap) const override;

  // Prepares the Gecko storage and starts the host (ready later).
  bool initialize(const EngineStorageManager &storage) override;
  EngineView *createView(QWidget *parent = nullptr) override;
  EngineView *createEphemeralView(QWidget *parent = nullptr) override;
  // DaliNira's cookie setting (allow_all, third_party, block_all), applied
  // to the host now and at every (re)start of its session.
  void setCookiePolicy(const QString &policy) override;
  // Live-applicable Gecko preferences (GeckoHostProcess::livePreferencesFor),
  // applied immediately to the running host and re-applied on session ready.
  void setLivePreferences(const QJsonObject &prefs);
  EngineProfile *profile() const override { return profile_.get(); }

  // Publish the profile’s fingerprinting, cookie and script policies.
  void bindPrivacyControls(SiteProtectionService *protection);
  // Selects the active fingerprinting protection strength ("standard" or "strict")
  // applied by privacy.js on top of Gecko's ESR defaults.
  void setFingerprintingProfile(const QString &profile);
  // Persist genuine Gecko ETP blocking events to the normal profile's local store.
  void bindTrackerStats(TrackerStatsStore *stats);
  // Forget a site: its cookies, storage and caches in the Gecko profile.
  bool clearSiteData(const QString &host) override;
  bool supportsProfileWideDataClearing() const override;
  void querySiteDataUsage(std::function<void(bool ok, const QJsonObject &data, const QString &error)> done) override;
  void clearBrowsingData(bool cookies, bool siteData, bool cache, const QString &timeRange,
                         std::function<void(bool ok, const QJsonObject &data, const QString &error)> done) override;
  void clearSiteDataScoped(const QString &host, bool cookies, bool siteData, bool cache,
                           std::function<void(bool ok, const QJsonObject &data, const QString &error)> done) override;
  // True while Mozilla-signed uBlock Origin is active in the Gecko host.
  bool isUBlockOriginActive() const;
  GeckoSession *session() const { return session_; }
  GeckoNativeDisplayTransport *nativeDisplay() const { return config_.nativeDisplay.get(); }
  // The bundled standard fonts state the running host was started with (a
  // changed setting applies only after a host restart).
  GeckoHostProcess::StandardFontsResult standardFonts() const;
  // The surface of the session's first host display window.
  GeckoPresentationSurface *surface() const { return surface_; }
  // The surface of `view`'s browser window (multi-window-v1: the one bound
  // to its host display window; the first surface until it is bound).
  GeckoPresentationSurface *surfaceFor(const QWidget *view) const;

  // multi-window-v1: the host display window of browser window `window`,
  // bound on first use: the first window to ask gets the host's first
  // display window, every other a new one (create_window). Empty: none (no
  // feature, session not ready, refused, or its display window closed).
  QString hostWindowFor(QWidget *window, bool isPrivate = false);
  // Its display window exists, with its first tab (a new tab may go there).
  bool isHostWindowReady(QWidget *window) const;
  // What closing browser window `window` needs from the host first.
  enum class WindowClosure {
    None,         // nothing (no host, or no display window of its own)
    CloseWindow,  // closing its display window; others remain (requestWindowClose)
    Shutdown,     // the guarded shutdown: no other window shows Gecko (requestShutdown)
  };
  WindowClosure closureFor(QWidget *window) const;
  // Guarded close of `window`'s display window: its pages' beforeunload
  // handlers need the user's confirmation, bound to the documents shown.
  void requestWindowClose(QWidget *window, std::function<void(bool)> done);
  // `window` closes without the host (WindowClosure::None): a display window
  // still opening for it is closed once it opens; it never gets another.
  void releaseHostWindow(QWidget *window);
  GeckoShortcutRouter *shortcutRouter() const { return shortcutRouter_; }
  QString lastError() const { return lastError_; }
  QString dataDirectory() const { return dataDirectory_; }

  // The next createView() shows this host tab (one a page opened).
  void adoptHostTab(const QString &tabId) { adoptNext_ = tabId; }
  // Guarded session shutdown, separate from final resource cleanup.
  void requestShutdown(QWidget *parent, std::function<void(bool)> done);
  // At exit: guarded shutdown, then bounded cleanup only after acceptance.
  bool shutdownHost(int timeoutMs);

  void setDiscardConfirmation(DiscardConfirmation confirmation) { confirmation_ = std::move(confirmation); }
  bool confirmDiscard(QWidget *parent, const QString &title) const;

  // A download of a Gecko page, for DaliNira's download manager: Gecko itself
  // never writes it.
  static std::optional<EngineDownloadContext> downloadContext(const QJsonObject &request);

 signals:
  void downloadContextRequested(const dalinira::engine::EngineDownloadContext &context);
  // Any surface's status changed (views repaint).
  void presentationStatusChanged();
  // multi-window-v1: `window`'s display window is ready (isHostWindowReady),
  // or could not be created.
  void hostWindowReady(QWidget *window);
  void hostWindowFailed(QWidget *window, const QString &reason);

 protected:
  bool eventFilter(QObject *watched, QEvent *event) override;

 private:
  bool shutdownPending_ = false;
  // Session generation whose guarded shutdown the host completed (0 = none).
  quint64 shutdownCompletedGeneration_ = 0;
  bool clearInFlight_ = false;
  QPointer<SiteProtectionService> siteProtection_;
  QPointer<TrackerStatsStore> trackerStats_;
  QString fingerprintingProfile_ = QStringLiteral("standard");
  void applyPrivacyControls();
  friend class GeckoEngineView;
  friend class GeckoShortcutRouter;
  void registerView(GeckoEngineView *view);
  void unregisterView(GeckoEngineView *view);
  // A host tab no view shows yet for `view` (its adopted tab, else the host's
  // own first tab); null: create one.
  GeckoSessionView *takeHostTab(GeckoEngineView *view, const QString &windowId = {});
  void expectCreatedTab(GeckoRequest *request, GeckoEngineView *view);
  void onViewCreated(GeckoSessionView *view, const QString &source);
  GeckoEngineView *viewShowing(const QString &tabId) const;

  // One browser window and its host display window (multi-window-v1).
  struct HostWindow {
    QPointer<QWidget> owner;  // null: the browser window is gone
    QString windowId;
    GeckoPresentationSurface *surface = nullptr;
    bool ready = false;    // created, with its first tab
    bool closed = false;   // closed, failed, or never to be used again
    bool closing = false;  // a guarded close is in progress
    bool released = false; // its browser window closed (releaseHostWindow)
    bool isPrivate = false;  // a private display window
    bool shown() const { return owner && !released && !closed; }
  };
  HostWindow *hostWindow(const QWidget *window);
  const HostWindow *hostWindow(const QWidget *window) const;
  HostWindow *hostWindowById(const QString &windowId);
  void onWindowOpened(const QString &windowId);
  void onWindowClosed(const QString &windowId);
  std::list<HostWindow> hostWindows_;  // stable element addresses
  QSet<QString> orphans_;  // display windows to close once their first tab is known

  Config config_;
  GeckoSession *session_ = nullptr;
  GeckoPresentationSurface *surface_ = nullptr;
  GeckoShortcutRouter *shortcutRouter_ = nullptr;
  std::unique_ptr<EngineProfile> profile_;
  QString cookiePolicy_;
  void applyCookiePolicy();
  QJsonObject livePreferences_;
  void applyLivePreferences();
  QList<QPointer<GeckoEngineView>> views_;
  QHash<const GeckoEngineView *, QString> adopted_;  // view → host tab it adopts
  QStringList spareTabs_;    // host tabs of the host's own (first tab, replacements)
  QStringList contentTabs_;  // tabs pages opened, until a view adopts them
  QHash<QString, QPointer<GeckoEngineView>> expectedCreations_;  // request id → view
  QString adoptNext_;
  QString dataDirectory_;
  QString milestone_;
  QString lastError_;
  DiscardConfirmation confirmation_;
};

}  // namespace dalinira::engine
