#pragma once

#include <QWidget>
#include <QStringList>
#include <QUrl>
#include <QString>
#include <QIcon>
#include <QImage>
#include <QVariant>
#include <QJsonObject>
#include <QPoint>
#include <functional>
#include <utility>
#include <optional>
#include "engine/engine_type.h"
#include "engine/tab_lifecycle_state.h"
#include "engine/web_app_manifest.h"

namespace dalinira::engine {

enum class AudioOperation { Bootstrap, Parameters, EqualizerBand, CompressorMeter, LimiterMeter };

// Which commands a page text field's edit menu offers (the field's editor
// state when it was right-clicked). Paste depends on the clipboard, which the
// browser checks itself.
enum EditMenuFlag : int {
  EditCanUndo = 1 << 0,
  EditCanCut = 1 << 1,
  EditCanCopy = 1 << 2,
  EditCanDelete = 1 << 3,
  EditCanSelectAll = 1 << 4,
};

// A script injected at document start, described independently of the
// engine's own script types.
struct DocumentScript {
  QString source;
  bool mainWorld = false;  // The page's own world (scriptlets patching page APIs).
  bool allFrames = false;
  bool reapply = false;    // Idempotent; re-run in the live document on refresh.
  // Kept registered across navigations (not replaced at each one), limited
  // to the documents of allowList ("scheme://host/*" patterns): in place
  // before a document starts, however the navigation to it began.
  bool persistent = false;
  QStringList allowList;
};

class EngineView : public QWidget {
  Q_OBJECT
 public:
  explicit EngineView(QWidget *parent = nullptr) : QWidget(parent) {}
  ~EngineView() override = default;

  virtual EngineType engineType() const { return EngineType::Gecko; }
  virtual QUrl url() const { return QUrl(); }
  virtual QString title() const { return QString(); }
  virtual QString documentId() const { return QString(); }
  virtual bool isPrivateBrowsing() const { return false; }
  virtual bool isLoading() const { return false; }
  virtual QIcon icon() const { return QIcon(); }

  // User-approved login form autofill bound to `expectedDocumentId` and
  // canonical HTTPS `expectedOrigin`.
  virtual void fillLoginForm(const QString &expectedDocumentId, const QString &expectedOrigin,
                             const QString &username, const QString &password,
                             std::function<void(bool)> callback = {}) {
    Q_UNUSED(expectedDocumentId);
    Q_UNUSED(expectedOrigin);
    Q_UNUSED(username);
    Q_UNUSED(password);
    if (callback) callback(false);
  }

  virtual void load(const QUrl &url) { Q_UNUSED(url); }
  virtual void reload() {}
  virtual void stop() {}
  virtual void back() {}
  virtual void forward() {}
  virtual bool canGoBack() const { return false; }
  virtual bool canGoForward() const { return false; }

  // Native engine views may own a surface outside QWidget's paint stack.
  // BrowserWindow calls this before and after changing the active stack page
  // so hidden native surfaces cannot remain mapped above shared Qt UI.
  virtual void setEngineActive(bool active) { Q_UNUSED(active); }
  virtual bool isEngineActive() const { return isVisible(); }

  // Shared tab lifecycle (see tab_lifecycle_state.h). Engines without a
  // mechanism stay Active and refuse other states.
  virtual TabLifecycleState lifecycleState() const { return TabLifecycleState::Active; }
  virtual bool setLifecycleState(TabLifecycleState state) { return state == TabLifecycleState::Active; }
  // true means accepted; only completion confirms that the state was reached.
  // Existing engines complete within this call. Native IPC engines override it.
  // Only an explicit user request may ask about beforeunload during discard.
  virtual bool requestLifecycleState(TabLifecycleState state, std::function<void(bool)> done, bool userInitiated = false) {
    Q_UNUSED(userInitiated);
    const bool reached = setLifecycleState(state);
    done(reached);
    return reached;
  }
  // An async engine must invalidate/supersede its pending request. A late
  // completion must not apply the cancelled state to a newly selected document.
  virtual void cancelLifecycleTransition() {}
  virtual bool requiresKnownUnsavedInputForDiscard() const { return false; }
  // Whether setLifecycleState can reach `state` on this engine at all. It may
  // still refuse a supported state for the moment (e.g. while on screen).
  virtual bool supportsLifecycleState(TabLifecycleState state) const { return state == TabLifecycleState::Active; }
  // std::nullopt means the current document could not be checked.
  virtual void checkUnsavedInput(std::function<void(std::optional<bool>)> callback);
  // Asks whether the tab may close. Engines whose pages can veto it (an
  // unsaved document's beforeunload) answer later, after asking the user;
  // the default allows it at once, from within this call.
  virtual void requestClose(std::function<void(bool allowed)> done) { done(true); }
  // Whether the page is currently producing sound.
  virtual bool isAudible() const { return false; }
  // A modal page dialog (alert/confirm/prompt/beforeunload) is open.
  virtual bool hasOpenDialog() const { return false; }
  // The OS process rendering this page (its Gecko content process); 0 while
  // there is none (sleeping, not started) or it is unknown.
  // Feeds the shared tab resource model (desktop_tabs/tab_resource_model.h).
  virtual qint64 contentProcessId() const { return 0; }

  // The document scripts this view installs at each navigation changed (a
  // browser service's answer for the current URL): reinstall them for the
  // next document. Engines without per-view document scripts ignore it.
  virtual void refreshDocumentScripts() {}

  virtual void runJavaScript(const QString &script,
                             std::function<void(const QVariant &)> callback = {}) {
    Q_UNUSED(script);
    if (callback) callback(QVariant());
  }
  // Runs `script` in DaliNira's isolated JavaScript world of the page (the
  // world of a privileged page operation): the page's own scripts can
  // neither read nor call what lives there.
  virtual void runIsolatedJavaScript(const QString &script,
                                     std::function<void(const QVariant &)> callback = {}) {
    Q_UNUSED(script);
    if (callback) callback(QVariant());
  }

  virtual qreal zoomFactor() const { return 1.0; }
  virtual void setZoomFactor(qreal factor) { Q_UNUSED(factor); }

  virtual void findText(const QString &text, bool forward = true, bool caseSensitive = false) {
    Q_UNUSED(text);
    Q_UNUSED(forward);
    Q_UNUSED(caseSensitive);
  }
  virtual void clearFind() {}

  // Read-only selection for shared Find UI. Engines with fixed actors can
  // implement this without accepting embedder JavaScript.
  virtual void requestSelectedText(std::function<void(const QVariant &)> callback) {
    runIsolatedJavaScript(QStringLiteral("String(window.getSelection ? window.getSelection() : '')"),
                          std::move(callback));
  }

  // Fixed translation runtime operations. Native actors override this while
  // script engines keep the existing shared runtime and isolated world.
  virtual void requestTranslationOperation(const QString &operation, const QJsonObject &arguments,
                                           std::function<void(const QVariant &)> callback);

  // The shared controller supplies the existing reference script for script
  // engines. Native actor engines override this and send only typed arguments.
  virtual void requestAudioOperation(AudioOperation operation, const QJsonObject &arguments,
                                     const QString &referenceScript, std::function<void(const QVariant &)> callback = {}) {
    Q_UNUSED(operation);
    Q_UNUSED(arguments);
    runJavaScript(referenceScript, std::move(callback));
  }

  // The page's article for reader mode: DaliNira's one extraction
  // (core/resources/reader_article.js) as a map, or an invalid value.
  // Script engines run it in the page; fixed-actor engines override this.
  virtual void configureAudioBootstrap(const QJsonObject &config, const QUrl &localPlayer) { Q_UNUSED(config); Q_UNUSED(localPlayer); }
  virtual void requestReaderArticle(std::function<void(const QVariant &)> callback);
  static QString readerArticleScript();

  // The visible page as an image (a null image when unavailable). Engines
  // whose page is a foreign native surface override this: grab() sees only
  // the Qt widget, not that surface.
  virtual void requestSnapshot(std::function<void(const QImage &)> callback);

  // The tab menu's "Mute site" for engines that can mute a page's sound.
  virtual bool supportsAudioMute() const { return false; }
  virtual bool isAudioMuted() const { return false; }
  virtual void setAudioMuted(bool muted) { Q_UNUSED(muted); }

  // Leaves page (element) fullscreen, e.g. when the user presses Escape.
  virtual void exitFullScreen() {}

  // Runs a command of the edit menu last opened for this view's text field
  // (editableContextMenuRequested): "undo", "cut", "copy", "paste", "delete"
  // or "selectAll". Engines without that menu ignore it.
  virtual void runContextMenuEdit(const QString &command) { Q_UNUSED(command); }

  // The current document as an installable web app; webAppChanged() says
  // when it changes (a new document starts not installable).
  virtual WebAppManifest webApp() const { return {}; }
  // The launcher icon of the current document's app (its own manifest icon),
  // or a null image. `callback` always runs once.
  virtual void requestWebAppIcon(std::function<void(const QImage &)> callback) { callback(QImage()); }

  virtual void print() {}
  // Engines without a print dialog of their own print to the printer the
  // user chose in DaliNira's own print dialog; print()
  // is then not called.
  virtual bool hasOwnPrintDialog() const { return true; }
  virtual void printToPrinter(const QString &printerName, int copies) { Q_UNUSED(printerName); Q_UNUSED(copies); }
  virtual void printToPdf(const QString &filePath) { Q_UNUSED(filePath); }
  // Saves `url` through the engine's own download path, which hands it to
  // DaliNira's download manager. Engines without one ignore it; callers
  // check EngineCapability::Downloads first.
  virtual void downloadUrl(const QUrl &url) { Q_UNUSED(url); }

 signals:
  void urlChanged(const QUrl &url);
  // canGoBack()/canGoForward() may have changed without a URL change (a
  // frame's own history entry, or history reported after the URL).
  void navigationStateChanged();
  void titleChanged(const QString &title);
  void loadStarted();
  void loadFinished(bool success);
  void loadProgress(int progress);
  void iconChanged(const QIcon &icon);
  void newWindowRequested(const QUrl &url);
  void webProcessTerminated(int reason);
  void findResultFound(int activeMatch, int numberOfMatches);
  void internalNavigationRequested(const QUrl &url);
  // The page entered (true) or left (false) element fullscreen; the browser
  // window follows.
  void fullScreenRequested(bool on);
  // Pointer motion over the page, in global Qt coordinates, from engines whose
  // page is a separate native window that hides pointer moves from Qt
  // (the embedded Gecko host window). Event-driven: one per real pointer move.
  void pagePointerMoved(const QPoint &globalPos);
  void lifecycleStateChanged(dalinira::TabLifecycleState state);
  // A manual lifecycle operation is waiting for an explicit user decision.
  // Native work still has a bounded timeout after that decision.
  void lifecycleConfirmationPendingChanged(bool waiting);
  void audibleChanged(bool audible);
  void dialogStateChanged(bool open);
  void linkContextMenuRequested(const QUrl &linkUrl, const QString &linkText, const QPoint &globalPos);
  void selectionContextMenuRequested(const QString &selectedText, const QPoint &globalPos);
  void pageContextMenuRequested(const QPoint &globalPos);
  // A right-click in a page's editable text field; `editFlags` are
  // EditMenuFlag values. Its commands go back through runContextMenuEdit().
  void editableContextMenuRequested(int editFlags, const QPoint &globalPos);
  void webAppChanged();
  // An engine event (a page click, a new document, the tab hiding) that must
  // close the content context menu opened for this view. Engines whose page
  // is a separate native client (the Gecko host) need it:
  // Qt's popup cannot always see those clicks itself.
  void contextMenuDismissRequested();
  // The page called window.close() on a window it was allowed to close (one
  // a script opened); the browser closes the tab.
  void windowCloseRequested();
};

} // namespace dalinira::engine
