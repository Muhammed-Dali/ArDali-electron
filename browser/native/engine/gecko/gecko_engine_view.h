#pragma once

#include <QList>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QHash>
#include <QUrl>
#include <functional>
#include <memory>
#include <utility>

#include "engine/engine_view.h"
#include "engine/engine_download_context.h"

namespace dalinira::engine {

class GeckoBackend;
class GeckoRequest;
class GeckoSessionView;

// A browser tab on the experimental Gecko engine: one tab of the Gecko host
// (GeckoSessionView), shown through the host's shared surface while it is
// the active tab of its window.
//
// The host tab is asynchronous: until it exists, commands wait in order (the
// first http(s) URL goes with the tab's creation). Gecko pages are http(s)
// only in ordinary URL commands; the named DaliNira New Tab document uses
// a separate feature-negotiated, identity-bound internal-page API. A crashed page is recovered by reload(); a page
// with unsaved changes closes only after the user confirmed (requestClose).
class GeckoEngineView : public EngineView {
  Q_OBJECT

 public:
  explicit GeckoEngineView(GeckoBackend *backend, QWidget *parent = nullptr);
  ~GeckoEngineView() override;

  EngineType engineType() const override { return EngineType::Gecko; }
  QUrl url() const override;
  QString title() const override;
  QString documentId() const override;
  // Authoritative current document; unlike url(), never a pending intent.
  QUrl documentUrl() const;
  void fillLoginForm(const QString &expectedDocumentId, const QString &expectedOrigin,
                     const QString &username, const QString &password,
                     std::function<void(bool)> callback = {}) override;
  GeckoRequest *answerNetwork(const QString &id, const QString &action, const QString &redirectUrl = {});
  bool isLoading() const override;
  void requestSelectedText(std::function<void(const QVariant &)> callback) override;
  void requestTranslationOperation(const QString &operation, const QJsonObject &arguments,
                                   std::function<void(const QVariant &)> callback) override;
  void configureAudioBootstrap(const QJsonObject &config, const QUrl &localPlayer) override;
  void requestAudioOperation(AudioOperation operation, const QJsonObject &arguments,
                             const QString &referenceScript, std::function<void(const QVariant &)> callback = {}) override;
  void checkUnsavedInput(std::function<void(std::optional<bool>)> callback) override;
  // page-tools-v1: reader mode, a picture of the page, printing and "Save
  // link as", through fixed host commands (no page script).
  void requestReaderArticle(std::function<void(const QVariant &)> callback) override;
  void requestSnapshot(std::function<void(const QImage &)> callback) override;
  bool hasOwnPrintDialog() const override { return false; }
  void printToPrinter(const QString &printerName, int copies) override;
  void printToPdf(const QString &filePath) override;
  void downloadUrl(const QUrl &url) override;
  bool supportsAudioMute() const override;
  bool isAudioMuted() const override { return audioMuted_; }
  void setAudioMuted(bool muted) override;
  bool isMediaPlaying() const;
  void setInactiveMediaSuspended(bool suspended);
  bool requiresKnownUnsavedInputForDiscard() const override { return true; }
  TabLifecycleState lifecycleState() const override;
  bool supportsLifecycleState(TabLifecycleState state) const override;
  bool setLifecycleState(TabLifecycleState state) override { return lifecycleState() == state; }
  bool requestLifecycleState(TabLifecycleState state, std::function<void(bool)> done, bool userInitiated = false) override;
  void cancelLifecycleTransition() override;

  void load(const QUrl &url) override;
  void reload() override;
  void stop() override;
  void back() override;
  void forward() override;
  bool canGoBack() const override;
  bool canGoForward() const override;

  void setEngineActive(bool active) override;
  bool isEngineActive() const override { return engineActive_; }
  void requestClose(std::function<void(bool allowed)> done) override;
  void requestCloseForDocument(const QString &document, std::function<void(bool allowed)> done);
  bool isAudible() const override;
  qint64 contentProcessId() const override;

  // M3-B6: the page's favicon, full-page zoom and Gecko's find in page.
  QIcon icon() const override;
  qreal zoomFactor() const override { return zoom_; }
  void setZoomFactor(qreal factor) override;
  void findText(const QString &text, bool forward = true, bool caseSensitive = false) override;
  void clearFind() override;
  void exitFullScreen() override;
  // context-menu-edit-v1: one command for the text field of the edit menu
  // last opened in this view's current document.
  void runContextMenuEdit(const QString &command) override;
  dalinira::engine::WebAppManifest webApp() const override { return webApp_; }
  void requestWebAppIcon(std::function<void(const QImage &)> callback) override;
  // DaliNira's decision on a permissionRequested() of this view; `remember`
  // when DaliNira keeps it (see GeckoSessionView::answerPermission).
  void answerPermission(const QString &permissionId, bool grant, bool remember = false);
  bool hasCurrentPermission(const QString &permissionId) const;

  void prepareNewTab(const QByteArray &markup, const QJsonObject &state);
  // DaliNira's New Tab is what this tab shows or is loading: the browser asked
  // for it last, and its document is (or is about to be) the New Tab page.
  // A web page (a restored session tab, any site) is never one.
  bool showsNewTab() const;
  void updateNewTabState(const QJsonObject &state);
  QJsonObject extensionAction() const { return extensionAction_; }
  void clickExtensionAction();
  void deliverNewTabSuggestions(qint64 requestId, const QString &query, const QJsonArray &rows);
  void commitNewTabAction(const QJsonObject &event, const QJsonObject &effect, std::function<void()> committed);
  bool isHostSelectionConfirmed() const { return engineActive_ && activationConfirmed_ && activationRequest_.isNull(); }
  QString hostTabId() const;
  // A private page: its tab lives in its browser window's private display window.
  void setPrivateBrowsing(bool isPrivate) { privateBrowsing_ = isPrivate; }
  bool isPrivateBrowsing() const override { return privateBrowsing_; }
  bool isCrashed() const;
  // A native Qt popup consumed a real outside right-click. Re-enter Gecko's
  // context-menu path at that page position, without replaying page clicks.
  void requestContextMenu(const QPoint &position, bool shift);

  // M3-B8 Phase 1d (tab-move-v1): moves this tab's live document to the host
  // display window of browser window `destination` (created on first use).
  // `done` runs once: `moved` only after the host confirmed the move (its
  // tab-moved and reply); the widget itself stays where it is, the caller
  // reparents it. Refused at once without the feature, while another move,
  // a close, a crash, a picker or the tab's creation is in progress.
  void moveToWindow(QWidget *destination, std::function<void(bool moved, const QString &code)> done);
  bool isTransferring() const { return moving_; }
  // Whether a move could start now (the feature, a bound live tab, nothing in progress).
  bool canTransfer() const;
  // Why the page is not shown (no host tab yet, Gecko stopped, another window).
  QString status() const { return status_; }

 signals:
  void mediaPlayingChanged(bool playing);
  // A download this private page started (see GeckoBackend::downloadContext).
  void privateDownloadRequested(const dalinira::engine::EngineDownloadContext &context);
  void networkRequested(const QJsonObject &request);
  void newTabRequested();
  void internalAction(const QJsonObject &event);
  void extensionActionChanged();
  // Gecko opened a tab for this window. Only page popups carry a blocker opener.
  void contentTabOpened(const QString &hostTabId, bool activate, bool pagePopup);
  // Geolocation or notifications for this tab's current top-level document
  // (`origin`), to be decided by DaliNira (answerPermission). Every other
  // permission is denied in the host. The host denies it as well when the
  // document changes first (permissionCancelled).
  void permissionRequested(const QString &permissionId, const QString &kind, const QUrl &origin);
  void loginFormDetected(const QString &documentId, const QString &origin);
  void loginSubmitted(const QString &documentId, const QString &origin,
                      const QString &username, const QString &password);
  void loginFieldFocusChanged(const QString &documentId, const QString &origin,
                              bool focused, const QPoint &globalAnchorPos, int fieldHeight);
  void permissionCancelled(const QString &permissionId);

 protected:
  void paintEvent(QPaintEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;
  void focusInEvent(QFocusEvent *event) override;
  void hideEvent(QHideEvent *event) override;

 public:
  // New Tab customisation changed: the shared New Tab picture is dropped.
  static void invalidateNewTabSnapshot();
  // The presentation surface moved away from this view: `frame` is what it
  // showed (compositor-owned copy; null keeps the previous snapshot).
  void rememberPresentedFrame(const QImage &frame);

 private:
  // The page's last presented frame, kept when this view is hidden and painted
  // until the native page is presented again (a tab switch shows the view
  // before the page surface moves into it): no flash of a flat colour.
  void captureSnapshot();
  bool sharesNewTabSnapshot() const { return showsNewTab() && !privateBrowsing_; }
  QImage snapshot_;
  bool privateBrowsing_ = false;
  bool audioMuted_ = false;
  bool inactiveMediaSuspended_ = false;
  void applyAudioMute();
  void applyInactiveMediaState();
  struct ReaderTransfer {
    QString document;
    QString text;
    std::function<void(const QVariant &)> callback;
  };
  void continueReaderArticle(const std::shared_ptr<ReaderTransfer> &transfer, const QString &operation,
                             const QJsonObject &arguments);
  // A page-tools command for the current web document, or nullptr.
  GeckoRequest *submitPageTool(const QString &type, QJsonObject fields, int timeoutMs);
  QString exportPath(const QString &token, const QString &extension) const;
  void requestPageOperation(const QString &operation, std::function<void(const QVariant &)> callback);
  void syncInactivePresentation();
  qint64 lifecycleSerial_ = 0;
  bool lifecyclePending_ = false;
  qint64 lifecycleConfirmationSerial_ = 0;
  TabLifecycleState lifecycleTarget_ = TabLifecycleState::Active;
  friend class GeckoBackend;
  using Command = std::function<GeckoRequest *(GeckoSessionView *)>;

  void createHostTab();
  void bind(GeckoSessionView *view);
  void run(Command command);
  void navigate(const QString &type, QJsonObject fields = {});
  void flush();
  void present();
  void setStatus(const QString &status);
  void hostTabFailed(const QString &reason);

  QPointer<GeckoBackend> backend_;
  QPointer<GeckoSessionView> view_;
  QUrl requestedUrl_;     // what the browser asked for (may be dalinira://)
  QUrl initialUrl_;       // an http(s) URL for the host tab's creation
  QList<Command> queue_;  // waits for the host tab
  QString status_;
  bool engineActive_ = false;
  bool creating_ = false;
  bool closing_ = false;
  bool moving_ = false;    // a tab move is in progress (moveToWindow)
  void onWindowChanged();
  QByteArray pendingNewTab_;
  QJsonObject newTabState_;
  QJsonObject extensionAction_;
  bool newTabLoading_ = false;
  // The host refused the New Tab load for a document that was replaced in
  // the meantime (a fresh tab's placeholder about:blank): it is sent again,
  // a bounded number of times, once the host reports the next document.
  int newTabRetries_ = 0;
  QString newTabStaleDocument_;
  void diagnoseNewTab(const char *point, const QString &detail = {});
  quint64 presentationEpoch_ = 0;
  // The edit menu last opened here (context-menu-edit-v1): its host menu id
  // and document; cleared when a command is sent.
  QString editMenuId_;
  QString editMenuDocument_;
  // web-app-v1: the current document's app state.
  dalinira::engine::WebAppManifest webApp_;
  bool activationConfirmed_ = false;
  QPointer<GeckoRequest> activationRequest_;
  qreal zoom_ = 1.0;          // requested; corrected by the host's reply
  qreal appliedZoom_ = 1.0;   // last factor the host confirmed
  quint64 zoomRequest_ = 0;
  qint64 findSequence_ = 0;   // results of an older search are ignored
  QString findText_;
  bool findCaseSensitive_ = false;
  QHash<QString, QString> pendingPermissions_;  // native request ID -> document ID
  void invalidatePermissions();
  void publishNewTab();
  QMetaObject::Connection windowWait_;     // multi-window-v1: its display window opening
  QMetaObject::Connection windowFailure_;
};

}  // namespace dalinira::engine
