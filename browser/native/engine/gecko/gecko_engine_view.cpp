#include "engine/gecko/gecko_engine_view.h"

#include <QDateTime>
#include <QLoggingCategory>
#include <QMetaMethod>
#include <QPainter>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QTimer>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QUuid>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <algorithm>
#include <vector>
#include <memory>

#include "engine/gecko/gecko_backend.h"
#include "engine/gecko/gecko_presentation_surface.h"
#include "engine/gecko/gecko_session.h"

Q_LOGGING_CATEGORY(lcGeckoView, "dalinira.gecko.view")
// Startup barrier marks (epoch ms). Off unless QT_LOGGING_RULES enables
// dalinira.gecko.startup.info: measurement only, no behaviour.
Q_LOGGING_CATEGORY(lcGeckoStartupView, "dalinira.gecko.startup", QtWarningMsg)

namespace dalinira::engine {

namespace {

bool isWebUrl(const QUrl &url) {
  const QString scheme = url.scheme().toLower();
  return url.isValid() && (scheme == QLatin1String("http") || scheme == QLatin1String("https"));
}

// Only use this for reporting URLs already loaded by Gecko. Loading an
// extension page still requires an extension principal in the host.
bool isExtensionPageUrl(const QUrl &url) {
  return url.isValid() && url.scheme() == QLatin1String("moz-extension") &&
         !url.host().isEmpty() && url.userInfo().isEmpty() && url.port() == -1;
}

// "View page source" of a web page (the host checks the same).
bool isWebSourceUrl(const QUrl &url) {
  static const QString prefix = QStringLiteral("view-source:");
  const QString text = url.toString(QUrl::FullyEncoded);
  return url.scheme().toLower() == QLatin1String("view-source") && text.startsWith(prefix, Qt::CaseInsensitive) &&
         isWebUrl(QUrl(text.mid(prefix.size()), QUrl::StrictMode));
}

// A file name of the session's export directory (32 hex digits).
QString exportToken() { return QUuid::createUuid().toString(QUuid::Id128); }

}  // namespace

TabLifecycleState GeckoEngineView::lifecycleState() const {
  if (view_ && view_->snapshot().value(QStringLiteral("tabLifecycle")) == QLatin1String("discarded"))
    return TabLifecycleState::Discarded;
  return view_ && view_->snapshot().value(QStringLiteral("tabLifecycle")) == QLatin1String("frozen")
      ? TabLifecycleState::Frozen : TabLifecycleState::Active;
}

bool GeckoEngineView::supportsLifecycleState(TabLifecycleState state) const {
  return state == TabLifecycleState::Active || (backend_ &&
      ((state == TabLifecycleState::Frozen && backend_->session()->supportsLifecycleFreeze()) ||
       (state == TabLifecycleState::Discarded && backend_->session()->supportsLifecycleDiscard())));
}

bool GeckoEngineView::requestLifecycleState(TabLifecycleState state, std::function<void(bool)> done, bool userInitiated) {
  if (!done) return false;
  if (state == TabLifecycleState::Active && lifecycleState() == state && !lifecyclePending_) { done(true); return true; }
  if (!view_ || !backend_ || !backend_->session()->supportsLifecycleFreeze() || !supportsLifecycleState(state) ||
      view_->documentId().isEmpty() || closing_ || moving_ ||
      (state != TabLifecycleState::Active && (engineActive_ ||
        (view_->lifecycleState() != GeckoSessionView::State::Inactive && view_->snapshot().value(QStringLiteral("presented")).toBool(true)))) ||
      lifecycleSerial_ >= 9007199254740991LL) { done(false); return false; }
  if (state == lifecycleState() && !lifecyclePending_) { done(true); return true; }
  const auto serial = ++lifecycleSerial_;
  const QString document = view_->documentId();
  const quint64 intent = presentationEpoch_;
  const QPointer<GeckoSessionView> source = view_;
  const QPointer<GeckoEngineView> self = this;
  const bool restoring = lifecycleState() == TabLifecycleState::Discarded && state == TabLifecycleState::Active;
  lifecyclePending_ = true;
  lifecycleTarget_ = state;
  bool confirmed = false;
  if (state == TabLifecycleState::Discarded && view_->snapshot().value(QStringLiteral("hasBeforeUnload")).toBool()) {
    if (userInitiated) {
      lifecycleConfirmationSerial_ = serial;
      emit lifecycleConfirmationPendingChanged(true);
      if (self && source && self->backend_ && self->lifecycleSerial_ == serial && source->documentId() == document)
        confirmed = self->backend_->confirmDiscard(self, self->title());
      if (self && self->lifecycleConfirmationSerial_ == serial) {
        self->lifecycleConfirmationSerial_ = 0;
        emit self->lifecycleConfirmationPendingChanged(false);
      }
    }
    // Confirmation may enter a nested event loop: activation/navigation or
    // closure must cancel this exact transition before any resources go away.
    if (!self || !source || !confirmed || !self->backend_ || self->view_ != source || self->lifecycleSerial_ != serial ||
        source->documentId() != document || self->presentationEpoch_ != intent || self->engineActive_ || self->closing_ || self->moving_) {
      if (self && self->lifecycleSerial_ == serial) self->lifecyclePending_ = false;
      done(false);
      return false;
    }
  }
  const QString stateName = state == TabLifecycleState::Discarded ? QStringLiteral("discarded") :
      state == TabLifecycleState::Frozen ? QStringLiteral("frozen") : QStringLiteral("active");
  QJsonObject fields{{"tabId", source->tabId()}, {"documentId", document}, {"serial", serial}, {"state", stateName}};
  if (state == TabLifecycleState::Discarded) {
    fields.insert(QStringLiteral("manual"), userInitiated);
    fields.insert(QStringLiteral("discard"), confirmed);
  }
  auto *request = backend_->session()->submit(QStringLiteral("set_lifecycle"), fields, 4000);
  connect(request, &GeckoRequest::finished, request,
          [self, source, serial, document, state, stateName, restoring, done = std::move(done)](const QString &status, const QJsonObject &result) {
    const bool current = self && source && self->view_ == source && self->lifecycleSerial_ == serial &&
        (restoring || source->documentId() == document);
    const auto data = result.value(QStringLiteral("data")).toObject();
    const bool reached = current && status == QLatin1String("completed") &&
        data.value(QStringLiteral("serial")).toInteger() == serial &&
        data.value(QStringLiteral("state")).toString() == stateName &&
        data.value(QStringLiteral("documentId")).toString() == source->documentId() && self->lifecycleState() == state;
    if (!reached && current && state != TabLifecycleState::Active)
      self->cancelLifecycleTransition(); // Supersede timed-out native work, not just its reply.
    if (self && self->lifecycleSerial_ == serial) {
      self->lifecyclePending_ = false;
      if (!reached && !self->closing_) self->setStatus(QStringLiteral("Tab lifecycle refused: ") + result.value(QStringLiteral("code")).toString(status));
    }
    done(reached);
    if (self && self->lifecycleSerial_ == serial) emit self->lifecycleStateChanged(self->lifecycleState());
  });
  return true;
}

void GeckoEngineView::cancelLifecycleTransition() {
  if (lifecyclePending_ && lifecycleTarget_ == TabLifecycleState::Active) return;
  if (!lifecyclePending_ && lifecycleState() == TabLifecycleState::Active) return;
  if (!requestLifecycleState(TabLifecycleState::Active, [](bool) {})) {
    ++lifecycleSerial_;
    lifecyclePending_ = false;
  }
}

void GeckoEngineView::syncInactivePresentation() {
  // New Tab keeps its existing presentation/authority path. Resource sleep
  // applies only to committed web documents, including behind a Qt pane.
  if (!engineActive_ && view_ && backend_ && backend_->session()->supportsLifecycleFreeze() &&
      !view_->documentId().isEmpty() && isWebUrl(documentUrl()))
    backend_->session()->submit(QStringLiteral("set_view_active"),
      {{"tabId", view_->tabId()}, {"documentId", view_->documentId()}, {"active", false}});
}

void GeckoEngineView::requestSelectedText(std::function<void(const QVariant &)> callback) {
  requestPageOperation(QStringLiteral("selection"), std::move(callback));
}

void GeckoEngineView::configureAudioBootstrap(const QJsonObject &config, const QUrl &localPlayer) {
  const QJsonObject bootstrap{{"config", config}, {"localMediaUrl", localPlayer.toString(QUrl::FullyEncoded)}};
  if (property("dalinira-gecko-audio-bootstrap").toJsonObject() == bootstrap) return;
  setProperty("dalinira-gecko-audio-bootstrap", bootstrap);
  if (view_ && backend_ && backend_->session()->supportsAudioEffects())
    backend_->session()->submit(QStringLiteral("configure_audio"), {{"tabId", view_->tabId()}, {"bootstrap", bootstrap}});
}

void GeckoEngineView::requestAudioOperation(AudioOperation operation, const QJsonObject &arguments,
                                            const QString &referenceScript, std::function<void(const QVariant &)> callback) {
  Q_UNUSED(referenceScript); // Never send or evaluate embedder source in Gecko.
  if (!callback) callback = [](const QVariant &) {};
  QString name;
  switch (operation) {
    case AudioOperation::Bootstrap: name = QStringLiteral("audio-bootstrap"); break;
    case AudioOperation::Parameters: name = QStringLiteral("audio-parameters"); break;
    case AudioOperation::EqualizerBand: name = QStringLiteral("audio-band"); break;
    case AudioOperation::CompressorMeter: name = QStringLiteral("audio-compressor-meter"); break;
    case AudioOperation::LimiterMeter: name = QStringLiteral("audio-limiter-meter"); break;
    default: callback(QVariant{}); return;
  }
  if (!view_ || !backend_ || !backend_->session()->supportsAudioEffects() || closing_ || moving_ || isLoading() ||
      lifecyclePending_ || lifecycleState() != TabLifecycleState::Active ||
      view_->documentId().isEmpty() || !isWebUrl(documentUrl()) ||
      QJsonDocument(arguments).toJson(QJsonDocument::Compact).size() > 16000) { callback(QVariant{}); return; }
  const QPointer<GeckoEngineView> self(this);
  const QPointer<GeckoSessionView> source(view_);
  const QString document = source->documentId();
  const quint64 epoch = presentationEpoch_;
  QJsonObject fields{{"tabId", source->tabId()}, {"documentId", document}, {"operation", name}, {"arguments", arguments}};
  const QUrl localPlayer = property("dalinira-local-media-url").toUrl();
  if (property("dalinira-trusted-local-media").toBool() && localPlayer == documentUrl() &&
      localPlayer.scheme() == QLatin1String("http") && localPlayer.host() == QLatin1String("127.0.0.1"))
    fields.insert(QStringLiteral("localMediaUrl"), localPlayer.toString(QUrl::FullyEncoded));
  auto *request = backend_->session()->submit(QStringLiteral("page_operation"), fields, 3000);
  connect(request, &GeckoRequest::finished, request,
    [self, source, document, epoch, callback = std::move(callback)](const QString &status, const QJsonObject &result) {
      const auto data = result.value(QStringLiteral("data")).toObject();
      const auto value = data.value(QStringLiteral("value"));
      const bool current = self && source && self->view_ == source && !self->closing_ && !self->moving_ &&
        !self->lifecyclePending_ && self->lifecycleState() == TabLifecycleState::Active &&
        self->presentationEpoch_ == epoch && source->documentId() == document && !source->isLoading() &&
        (source->lifecycleState() == GeckoSessionView::State::Active || source->lifecycleState() == GeckoSessionView::State::Inactive);
      callback(current && status == QLatin1String("completed") && data.value(QStringLiteral("documentId")) == document &&
        value.isObject() ? value.toVariant() : QVariant{});
    });
}

GeckoRequest *GeckoEngineView::submitPageTool(const QString &type, QJsonObject fields, int timeoutMs) {
  if (!view_ || !backend_ || !backend_->session()->supportsPageTools() || closing_ || moving_ ||
      view_->documentId().isEmpty() || !isWebUrl(documentUrl()))
    return nullptr;
  fields.insert(QStringLiteral("tabId"), view_->tabId());
  fields.insert(QStringLiteral("documentId"), view_->documentId());
  return backend_->session()->submit(type, fields, timeoutMs);
}

QString GeckoEngineView::exportPath(const QString &token, const QString &extension) const {
  return backend_->session()->runDirectory() + QStringLiteral("/exports/") + token + extension;
}

void GeckoEngineView::printToPdf(const QString &filePath) {
  if (filePath.isEmpty()) return;
  const QString token = exportToken();
  GeckoRequest *request = submitPageTool(QStringLiteral("print_pdf"), {{"token", token}}, 120000);
  if (!request) {
    qCWarning(lcGeckoView) << "nothing to print to PDF";
    return;
  }
  const QString source = exportPath(token, QStringLiteral(".pdf"));
  connect(request, &GeckoRequest::finished, request, [source, filePath](const QString &status, const QJsonObject &result) {
    bool saved = false;
    if (status == QLatin1String("completed") && QFileInfo(source).isFile()) {
      QFile::remove(filePath);  // the save dialog confirmed replacing it
      saved = QFile::rename(source, filePath) || QFile::copy(source, filePath);
    }
    QFile::remove(source);
    if (!saved) qCWarning(lcGeckoView) << "print to PDF failed:" << result.value(QStringLiteral("code")).toString(status);
  });
}

void GeckoEngineView::printToPrinter(const QString &printerName, int copies) {
  GeckoRequest *request = submitPageTool(QStringLiteral("print_document"),
      {{"printer", printerName}, {"copies", qBound(1, copies, 99)}}, 300000);
  if (!request) return;
  connect(request, &GeckoRequest::finished, request, [](const QString &status, const QJsonObject &result) {
    if (status != QLatin1String("completed"))
      qCWarning(lcGeckoView) << "printing failed:" << result.value(QStringLiteral("code")).toString(status);
  });
}

bool GeckoEngineView::supportsAudioMute() const {
  return view_ && backend_ && backend_->session()->supportsPageTools();
}

void GeckoEngineView::setAudioMuted(bool muted) {
  if (!supportsAudioMute()) return;
  audioMuted_ = muted;
  applyAudioMute();
}

void GeckoEngineView::setInactiveMediaSuspended(bool suspended) {
  if (inactiveMediaSuspended_ == suspended) return;
  inactiveMediaSuspended_ = suspended;
  applyInactiveMediaState();
  applyAudioMute();
}

void GeckoEngineView::applyInactiveMediaState() {
  if (!supportsAudioMute()) return;
  // A fixed Gecko command scoped to this view. It does not evaluate script
  // from Qt or grant the page any new capability.
  backend_->session()->submit(QStringLiteral("set_inactive_media"),
      {{QStringLiteral("tabId"), view_->tabId()},
       {QStringLiteral("suspended"), inactiveMediaSuspended_}}, 5000);
}

void GeckoEngineView::applyAudioMute() {
  if (!supportsAudioMute()) return;
  const bool requestedMute = audioMuted_;
  const bool suspended = inactiveMediaSuspended_;
  const QPointer<GeckoSessionView> source(view_);
  GeckoRequest *request = backend_->session()->submit(QStringLiteral("set_muted"),
      {{"tabId", view_->tabId()}, {"muted", requestedMute || suspended}}, 5000);
  connect(request, &GeckoRequest::finished, this,
          [this, source, requestedMute, suspended](const QString &status, const QJsonObject &result) {
    if (!source || source != view_ || requestedMute != audioMuted_ || suspended != inactiveMediaSuspended_) return;
    if (status == QLatin1String("completed")) {
      if (!suspended)
        audioMuted_ = result.value(QStringLiteral("data")).toObject().value(QStringLiteral("muted")).toBool(audioMuted_);
    } else {
      qCWarning(lcGeckoView) << "mute refused:" << result.value(QStringLiteral("code")).toString(status);
    }
  });
}

void GeckoEngineView::downloadUrl(const QUrl &url) {
  if (!isWebUrl(url)) return;
  GeckoRequest *request = submitPageTool(QStringLiteral("save_link"), {{"url", url.toString(QUrl::FullyEncoded)}}, 10000);
  if (!request) return;
  connect(request, &GeckoRequest::finished, request, [](const QString &status, const QJsonObject &result) {
    if (status != QLatin1String("completed"))
      qCWarning(lcGeckoView) << "save link refused:" << result.value(QStringLiteral("code")).toString(status);
  });
}

void GeckoEngineView::requestSnapshot(std::function<void(const QImage &)> callback) {
  if (!callback) return;
  const QString token = exportToken();
  GeckoRequest *request = submitPageTool(QStringLiteral("snapshot"),
      {{"token", token}, {"scale", qBound(0.5, devicePixelRatioF(), 4.0)}}, 30000);
  if (!request) {
    callback(QImage());
    return;
  }
  const QString source = exportPath(token, QStringLiteral(".png"));
  connect(request, &GeckoRequest::finished, request,
          [source, callback = std::move(callback)](const QString &status, const QJsonObject &) {
    QImage image;
    if (status == QLatin1String("completed")) image.load(source, "PNG");
    QFile::remove(source);
    callback(image);
  });
}

void GeckoEngineView::requestReaderArticle(std::function<void(const QVariant &)> callback) {
  if (!callback) return;
  if (!view_ || !backend_ || !backend_->session()->supportsPageTools() || closing_ || moving_ ||
      view_->documentId().isEmpty() || !isWebUrl(documentUrl())) {
    callback(QVariant{});
    return;
  }
  auto transfer = std::make_shared<ReaderTransfer>();
  transfer->document = view_->documentId();
  transfer->callback = std::move(callback);
  continueReaderArticle(transfer, QStringLiteral("reader-article"), {});
}

// One part of the article; the next is asked for until the whole text is
// here, all from the same document.
void GeckoEngineView::continueReaderArticle(const std::shared_ptr<ReaderTransfer> &transfer, const QString &operation,
                                            const QJsonObject &arguments) {
  if (!view_ || !backend_ || view_->documentId() != transfer->document) {
    transfer->callback(QVariant{});
    return;
  }
  GeckoRequest *request = backend_->session()->submit(QStringLiteral("page_operation"),
    {{"tabId", view_->tabId()}, {"documentId", transfer->document}, {"operation", operation}, {"arguments", arguments}}, 5000);
  connect(request, &GeckoRequest::finished, this, [this, transfer](const QString &status, const QJsonObject &result) {
    const QJsonObject data = result.value(QStringLiteral("data")).toObject();
    const QJsonValue value = data.value(QStringLiteral("value"));
    if (status != QLatin1String("completed") || data.value(QStringLiteral("documentId")).toString() != transfer->document ||
        !value.isObject()) {
      transfer->callback(QVariant{});  // also: the page has no article
      return;
    }
    const QJsonObject part = value.toObject();
    transfer->text += part.value(QStringLiteral("chunk")).toString();
    const qint64 next = part.value(QStringLiteral("next")).toInteger(-1);
    const qint64 total = part.value(QStringLiteral("total")).toInteger(-1);
    if (next != transfer->text.size() || next > total || total > 8 * 1024 * 1024) {
      transfer->callback(QVariant{});
      return;
    }
    if (next < total) {
      continueReaderArticle(transfer, QStringLiteral("reader-read"), {{"cursor", part.value(QStringLiteral("cursor")).toString()}});
      return;
    }
    const QJsonDocument article = QJsonDocument::fromJson(transfer->text.toUtf8());
    transfer->callback(article.isObject() ? QVariant(article.object().toVariantMap()) : QVariant{});
  });
}

void GeckoEngineView::requestTranslationOperation(const QString &operation, const QJsonObject &arguments,
                                                  std::function<void(const QVariant &)> callback) {
  if (!callback) return;
  if (!QStringList{"detect", "extract", "apply", "observe", "pending", "restore", "reset"}.contains(operation) || !view_ || !backend_ ||
      !backend_->session()->supportsTranslationOperations() || closing_ || moving_ || isLoading() ||
      view_->documentId().isEmpty() || !isWebUrl(documentUrl())) { callback(QVariant{}); return; }
  struct Transfer {
    QString text, cursor, upload, uploadCursor;
    qsizetype uploaded = 0;
    qint64 total = -1;
    QElapsedTimer deadline;
    QJsonObject arguments;
    std::function<void(const QVariant &)> done;
    std::function<void()> next;
  };
  auto transfer = std::make_shared<Transfer>();
  transfer->arguments = arguments;
  if (operation == QLatin1String("apply")) {
    transfer->upload = QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Compact));
    if (transfer->upload.size() > 8 * 1024 * 1024) { callback(QVariant{}); return; }
  }
  transfer->done = std::move(callback);
  transfer->deadline.start();
  const QPointer<GeckoEngineView> self(this);
  const QPointer<GeckoSessionView> source(view_);
  const QString document = source->documentId();
  const std::weak_ptr<Transfer> weak = transfer;
  const auto current = [self, source, document] {
    return self && source && self->view_ == source && self->backend_ && !self->closing_ && !self->moving_ &&
      !source->isLoading() && source->documentId() == document &&
      (source->lifecycleState() == GeckoSessionView::State::Active || source->lifecycleState() == GeckoSessionView::State::Inactive);
  };
  transfer->next = [weak, self, source, document, operation, current] {
    auto part = weak.lock();
    if (!part) return;
    if (!current() || part->deadline.elapsed() > 10000) { part->done(QVariant{}); return; }
    auto args = part->arguments;
    QString command = QStringLiteral("translation-") + operation;
    qsizetype sent = 0;
    if (part->uploaded < part->upload.size()) {
      auto end = std::min(part->uploaded + 8000, part->upload.size());
      if (end < part->upload.size() && part->upload.at(end - 1).isHighSurrogate() && part->upload.at(end).isLowSurrogate()) --end;
      const auto chunk = part->upload.mid(part->uploaded, end - part->uploaded);
      sent = chunk.size();
      args = {{"client", part->arguments.value("client")}, {"generation", part->arguments.value("generation")},
        {"lang", part->arguments.value("lang")}, {"offset", qint64(part->uploaded)}, {"total", qint64(part->upload.size())}, {"chunk", chunk}};
      if (!part->uploadCursor.isEmpty()) args.insert("cursor", part->uploadCursor);
      command = QStringLiteral("translation-write");
    } else if (!part->cursor.isEmpty()) {
      args.remove(QStringLiteral("items"));
      args.insert(QStringLiteral("cursor"), part->cursor);
      args.insert(QStringLiteral("offset"), qint64(part->text.size()));
      command = QStringLiteral("translation-read");
    }
    auto *request = self->backend_->session()->submit(QStringLiteral("page_operation"),
      {{"tabId", source->tabId()}, {"documentId", document},
       {"operation", command},
       {"arguments", args}}, 3000);
    connect(request, &GeckoRequest::finished, request,
      [part, document, current, sent](const QString &status, const QJsonObject &result) {
        const auto data = result.value(QStringLiteral("data")).toObject();
        const auto value = data.value(QStringLiteral("value")).toObject();
        const QString cursor = value.value(QStringLiteral("cursor")).toString();
        if (!current() || part->deadline.elapsed() > 10000 || status != QLatin1String("completed") || data.value(QStringLiteral("documentId")) != document) {
          part->done(QVariant{}); return;
        }
        if (sent) {
          part->uploaded += sent;
          if (value.contains(QStringLiteral("stored"))) {
            if (value.value(QStringLiteral("stored")).toInteger(-1) != part->uploaded || part->uploaded >= part->upload.size() ||
                cursor.size() != 32 || (!part->uploadCursor.isEmpty() && part->uploadCursor != cursor)) { part->done(QVariant{}); return; }
            part->uploadCursor = cursor;
            part->next();
            return;
          }
          if (part->uploaded != part->upload.size()) { part->done(QVariant{}); return; }
        }
        const QString chunk = value.value(QStringLiteral("chunk")).toString();
        const qint64 total = value.value(QStringLiteral("total")).toInteger(-1);
        if (!value.value(QStringLiteral("chunk")).isString() || chunk.isEmpty() || chunk.size() > 8000 ||
            cursor.size() != 32 || (!part->cursor.isEmpty() && part->cursor != cursor) ||
            total < 0 || total > 8 * 1024 * 1024 || (part->total != -1 && total != part->total) ||
            value.value(QStringLiteral("next")).toInteger(-1) != part->text.size() + chunk.size() ||
            part->text.size() + chunk.size() > total) { part->done(QVariant{}); return; }
        part->cursor = cursor;
        part->total = total;
        part->text += chunk;
        if (part->text.size() < total) { part->next(); return; }
        QJsonParseError error;
        const auto parsed = QJsonDocument::fromJson(part->text.toUtf8(), &error);
        part->done(error.error == QJsonParseError::NoError && parsed.isObject() ? parsed.object().toVariantMap() : QVariant{});
      }, Qt::SingleShotConnection);
  };
  transfer->next();
}

void GeckoEngineView::checkUnsavedInput(std::function<void(std::optional<bool>)> callback) {
  if (!callback) return;
  requestPageOperation(QStringLiteral("unsaved-input"), [callback = std::move(callback)](const QVariant &value) {
    callback(value.typeId() == QMetaType::Bool ? std::optional<bool>(value.toBool()) : std::nullopt);
  });
}

void GeckoEngineView::requestPageOperation(const QString &operation, std::function<void(const QVariant &)> callback) {
  if (!callback) return;
  if (!view_ || closing_ || moving_ || !backend_ || !backend_->session()->supportsPageOperations() ||
      view_->documentId().isEmpty() || isLoading() || !isWebUrl(documentUrl())) {
    callback(QVariant());
    return;
  }
  const QString document = view_->documentId();
  const QPointer<GeckoSessionView> source = view_;
  const QPointer<GeckoEngineView> self = this;
  const quint64 epoch = presentationEpoch_;
  auto *request = backend_->session()->submit(QStringLiteral("page_operation"),
      {{"tabId", view_->tabId()}, {"documentId", document}, {"operation", operation}});
  connect(request, &GeckoRequest::finished, request,
          [self, source, document, epoch, operation, callback = std::move(callback)](const QString &status, const QJsonObject &result) {
    const QJsonObject data = result.value(QStringLiteral("data")).toObject();
    const auto value = data.value(QStringLiteral("value"));
    const bool current = self && source && !self->closing_ && !self->moving_ && self->view_ == source &&
        self->presentationEpoch_ == epoch && source->documentId() == document && !source->isLoading() &&
        (source->lifecycleState() == GeckoSessionView::State::Active ||
         source->lifecycleState() == GeckoSessionView::State::Inactive);
    callback(current && status == QLatin1String("completed") &&
                     data.value(QStringLiteral("documentId")).toString() == document &&
                     (operation == QLatin1String("selection") ? value.isString() && value.toString().size() <= 4096
                                                               : value.isBool())
                 ? value.toVariant() : QVariant());
  });
}

GeckoEngineView::GeckoEngineView(GeckoBackend *backend, QWidget *parent) : EngineView(parent), backend_(backend) {
  setFocusPolicy(Qt::StrongFocus);
  setAttribute(Qt::WA_OpaquePaintEvent);
  setStatus(QStringLiteral("Starting Gecko…"));
  if (backend_) {
    backend_->registerView(this);
    connect(backend_, &GeckoBackend::presentationStatusChanged, this, [this] { update(); });
  }
  // After the browser's first load(), so its URL goes with the creation.
  QTimer::singleShot(0, this, &GeckoEngineView::createHostTab);
}

GeckoEngineView::~GeckoEngineView() {
  if (!backend_) return;
  // Nobody is left to answer: denied.
  invalidatePermissions();
  if (view_ && backend_->session()->state() == GeckoSession::State::Ready &&
      view_->generation() == backend_->session()->generation() &&
      view_->snapshot().value("internalPage") == QLatin1String("newtab"))
    view_->retireNewTab(view_->snapshot().value("internalInstance").toString());
  backend_->surfaceFor(this)->release(this);
  backend_->unregisterView(this);
  // Widget disposal is not permission to destroy a live host document.
  // Detached tabs stay owned by the session until an explicit close/shutdown.
  if (view_ && view_->lifecycleState() != GeckoSessionView::State::Closed &&
      view_->lifecycleState() != GeckoSessionView::State::Lost)
    qCWarning(lcGeckoView) << "view disposed; retaining host document" << view_->tabId();

}

QString GeckoEngineView::hostTabId() const { return view_ ? view_->tabId() : QString(); }

QString GeckoEngineView::documentId() const { return view_ ? view_->documentId() : QString(); }

void GeckoEngineView::fillLoginForm(const QString &expectedDocumentId, const QString &expectedOrigin,
                                    const QString &username, const QString &password,
                                    std::function<void(bool)> callback) {
  if (!callback) callback = [](bool) {};
  const QUrl docUrl = documentUrl();
  const QUrl originUrl(expectedOrigin, QUrl::StrictMode);
  const QString canonicalDocOrigin =
      docUrl.isValid() && docUrl.scheme().toLower() == QLatin1String("https") &&
              !docUrl.host().isEmpty() && docUrl.userInfo().isEmpty()
          ? QStringLiteral("https://") + QString::fromLatin1(QUrl::toAce(docUrl.host().toLower())) +
                (docUrl.port() > 0 && docUrl.port() != 443 ? QLatin1Char(':') + QString::number(docUrl.port()) : QString())
          : QString();
  const bool validOrigin = !expectedOrigin.isEmpty() && originUrl.isValid() &&
      originUrl.scheme() == QLatin1String("https") && !originUrl.host().isEmpty() &&
      originUrl.userInfo().isEmpty() && (originUrl.path().isEmpty() || originUrl.path() == QLatin1String("/")) &&
      !originUrl.hasQuery() && !originUrl.hasFragment() && canonicalDocOrigin == expectedOrigin;
  if (privateBrowsing_ || !view_ || !backend_ || !backend_->session() ||
      !backend_->session()->supportsLoginFill() || closing_ || moving_ || isLoading() ||
      lifecyclePending_ || lifecycleState() != TabLifecycleState::Active ||
      !engineActive_ || view_->lifecycleState() != GeckoSessionView::State::Active ||
      expectedDocumentId.isEmpty() || view_->documentId() != expectedDocumentId ||
      !validOrigin || username.isEmpty() || username.size() > 1024 ||
      password.isEmpty() || password.size() > 4096) {
    callback(false);
    return;
  }
  const QPointer<GeckoEngineView> self(this);
  const QPointer<GeckoSessionView> source(view_);
  const quint64 epoch = presentationEpoch_;
  GeckoRequest *request = view_->fillLogin(expectedDocumentId, expectedOrigin, username, password);
  if (!request) {
    callback(false);
    return;
  }
  connect(request, &GeckoRequest::finished, request,
          [self, source, expectedDocumentId, expectedOrigin, epoch, callback = std::move(callback)](const QString &status, const QJsonObject &result) {
    const QJsonObject data = result.value(QStringLiteral("data")).toObject();
    const QUrl currentUrl = self ? self->documentUrl() : QUrl();
    const QString currentOrigin =
        currentUrl.isValid() && currentUrl.scheme().toLower() == QLatin1String("https") &&
                !currentUrl.host().isEmpty() && currentUrl.userInfo().isEmpty()
            ? QStringLiteral("https://") + QString::fromLatin1(QUrl::toAce(currentUrl.host().toLower())) +
                  (currentUrl.port() > 0 && currentUrl.port() != 443 ? QLatin1Char(':') + QString::number(currentUrl.port()) : QString())
            : QString();
    const bool current = self && source && self->view_ == source && !self->privateBrowsing_ &&
        !self->closing_ && !self->moving_ && !self->lifecyclePending_ &&
        self->lifecycleState() == TabLifecycleState::Active && self->engineActive_ &&
        self->presentationEpoch_ == epoch && source->documentId() == expectedDocumentId &&
        currentOrigin == expectedOrigin && !source->isLoading() &&
        source->lifecycleState() == GeckoSessionView::State::Active;
    callback(current && status == QLatin1String("completed") &&
             data.value(QStringLiteral("documentId")).toString() == expectedDocumentId &&
             data.value(QStringLiteral("filled")).toBool());
  });
}

bool GeckoEngineView::isCrashed() const {
  return view_ && view_->lifecycleState() == GeckoSessionView::State::Crashed;
}

void GeckoEngineView::setStatus(const QString &status) {
  if (status_ == status) return;
  status_ = status;
  update();
}

void GeckoEngineView::createHostTab() {
  if (view_ || creating_ || !backend_) return;
  GeckoSession *session = backend_->session();
  if (session->state() != GeckoSession::State::Ready) {
    if (session->state() == GeckoSession::State::Starting) {
      connect(session, &GeckoSession::ready, this, &GeckoEngineView::createHostTab, Qt::SingleShotConnection);
    } else if (session->state() == GeckoSession::State::Disconnected) {
      // Same explicit, bounded outcome as the tabs the lost session held.
      queue_.clear();
      setStatus(QStringLiteral("Gecko stopped. Restart DaliNira to use Gecko again."));
      emit loadFinished(false);
    } else {
      hostTabFailed(backend_->lastError().isEmpty() ? QStringLiteral("Gecko is not running") : backend_->lastError());
    }
    return;
  }
  // multi-window-v1: the tab goes to this browser window's own display
  // window, once it exists with its first tab.
  QString windowId;
  if (session->supportsMultiWindow()) {
    windowId = backend_->hostWindowFor(window(), privateBrowsing_);
    if (windowId.isEmpty()) {
      hostTabFailed(QStringLiteral("no Gecko window"));
      return;
    }
    if (!backend_->isHostWindowReady(window())) {
      if (!windowWait_) {
        windowWait_ = connect(backend_, &GeckoBackend::hostWindowReady, this, [this](QWidget *ready) {
          if (ready != window()) return;
          disconnect(windowWait_);
          disconnect(windowFailure_);
          createHostTab();
        });
        windowFailure_ = connect(backend_, &GeckoBackend::hostWindowFailed, this, [this](QWidget *failed, const QString &why) {
          if (failed != window()) return;
          disconnect(windowWait_);
          disconnect(windowFailure_);
          hostTabFailed(why);
        });
      }
      return;
    }
  }
  // A host tab nobody shows yet (the window's first tab, a page-opened tab).
  if (GeckoSessionView *spare = backend_->takeHostTab(this, windowId)) {
    const QUrl initial = initialUrl_;
    initialUrl_.clear();
    bind(spare);
    if (isWebUrl(initial) || isWebSourceUrl(initial)) load(initial);
    return;
  }
  creating_ = true;
  GeckoRequest *request = session->createView(initialUrl_, engineActive_, windowId, property("dalinira-gecko-audio-bootstrap").toJsonObject());
  initialUrl_.clear();
  backend_->expectCreatedTab(request, this);
  connect(request, &GeckoRequest::finished, this, [this](const QString &status, const QJsonObject &result) {
    creating_ = false;
    if (view_) return;  // bound already, from the creation event
    if (status == QLatin1String("completed") && backend_) {
      if (GeckoSessionView *created = backend_->session()->view(result.value(QStringLiteral("tabId")).toString())) {
        bind(created);
        return;
      }
    }
    hostTabFailed(result.value(QStringLiteral("code")).toString(status));
  });
}

void GeckoEngineView::hostTabFailed(const QString &reason) {
  qCWarning(lcGeckoView) << "no Gecko tab:" << reason;
  queue_.clear();
  setStatus(QStringLiteral("The Gecko tab could not be opened (%1).").arg(reason));
  emit loadFinished(false);
}

void GeckoEngineView::bind(GeckoSessionView *view) {
  qCInfo(lcGeckoStartupView) << "DNG-T view-bound" << QDateTime::currentMSecsSinceEpoch();
  view_ = view;
  const QJsonObject bootstrap = property("dalinira-gecko-audio-bootstrap").toJsonObject();
  if (!bootstrap.isEmpty() && backend_->session()->supportsAudioEffects())
    backend_->session()->submit(QStringLiteral("configure_audio"), {{"tabId", view_->tabId()}, {"bootstrap", bootstrap}});
  connect(backend_->session(), &GeckoSession::eventReceived, this, [this](const QJsonObject &event) {
    if(!view_ || event.value("tabId").toString()!=view_->tabId())return;
    if (event.value(QStringLiteral("type")) == QLatin1String("extension-action")) {
      extensionAction_ = event;
      emit extensionActionChanged();
    }
    // The host's own New Tab failure (its Ready/Presented handshake did not
    // complete in time): otherwise silent, the page stays blank.
    if(event.value("type")==QLatin1String("load-error") && event.value("error").toString().startsWith(QLatin1String("internal")))
      diagnoseNewTab("host-load-error", event.value("error").toString());
    if(event.value("type")==QLatin1String("state")){
      publishNewTab();
      if(view_->snapshot().value("internalPage")==QLatin1String("newtab") && newTabState_.value("revision").toInteger()>view_->snapshot().value("internalRevision").toInteger())
        view_->updateNewTabState(view_->snapshot().value("internalInstance").toString(),newTabState_);
    }
    if(event.value("type")==QLatin1String("internal-action") &&
       event.value("documentId").toString()==view_->documentId() &&
       event.value("instance")==view_->snapshot().value("internalInstance") && engineActive_ && activationConfirmed_)
      emit internalAction(event);
  });
  setStatus({});
  connect(view, &GeckoSessionView::urlChanged, this, [this](const QUrl &url) {
    if (isWebUrl(url) || isExtensionPageUrl(url) ||
        (url == QUrl(QStringLiteral("dalinira://newtab/")) && view_->snapshot().value("internalPage") == QLatin1String("newtab")))
      emit urlChanged(url);
  });
  connect(view, &GeckoSessionView::historyChanged, this, &EngineView::navigationStateChanged);
  connect(view, &GeckoSessionView::networkRequested, this, &GeckoEngineView::networkRequested);
  // A page-opened tab's first requests may have come before this binding.
  for (const QJsonObject &held : view->takeHeldRequests()) emit networkRequested(held);
  connect(view, &GeckoSessionView::titleChanged, this, &EngineView::titleChanged);
  connect(view, &GeckoSessionView::iconChanged, this, &EngineView::iconChanged);
  connect(view, &GeckoSessionView::documentChanged, this, [this] {
    syncInactivePresentation();
    emit contextMenuDismissRequested();
    findText_.clear();
    ++findSequence_;
    invalidatePermissions();
  });
  connect(view, &GeckoSessionView::windowChanged, this, &GeckoEngineView::onWindowChanged);
  connect(view, &GeckoSessionView::findResult, this,
          [this](const QString &documentId, qint64 sequence, int current, int total) {
    if (sequence == findSequence_ && view_ && documentId == view_->documentId()) emit findResultFound(current, total);
  });
  // A right-click reaches the window's menus (EngineView's context-menu
  // signals) only for this view's current document while it is the shown
  // tab. Deliver on the next turn, outside the host's IPC dispatch, and
  // repeat the document/selection checks before opening the shared popup.
  connect(view, &GeckoSessionView::contextMenuRequested, this,
          [this](const QString &documentId, const QString &kind, const QUrl &linkUrl, const QString &linkText,
                 const QString &selectionText, const QPoint &position) {
    const auto current = [this, documentId, epoch = presentationEpoch_] {
      return view_ && epoch == presentationEpoch_ && documentId == view_->documentId() && engineActive_ && isVisible();
    };
    if (!current()) return;
    QTimer::singleShot(0, this, [this, current, kind, linkUrl, linkText, selectionText, position] {
      if (!current()) return;
      const qreal ratio = devicePixelRatioF();
      const QPoint local(qBound(0, qRound(position.x() / ratio), qMax(0, width() - 1)),
                         qBound(0, qRound(position.y() / ratio), qMax(0, height() - 1)));
      const QPoint globalPos = mapToGlobal(local);
      if (kind == QLatin1String("link")) emit linkContextMenuRequested(linkUrl, linkText, globalPos);
      else if (kind == QLatin1String("selection")) emit selectionContextMenuRequested(selectionText.trimmed(), globalPos);
      else emit pageContextMenuRequested(globalPos);
    });
  });
  // web-app-v1: the current document's app state; a new document starts
  // not installable.
  connect(view, &GeckoSessionView::webAppReported, this,
          [this](const QString &documentId, const dalinira::engine::WebAppManifest &app) {
    if (!view_ || documentId != view_->documentId() || webApp_ == app) return;
    webApp_ = app;
    emit webAppChanged();
  });
  connect(view, &GeckoSessionView::loginFormDetected, this,
          [this](const QString &documentId, const QString &origin) {
    if (privateBrowsing_ || !view_ || documentId != view_->documentId()) return;
    emit loginFormDetected(documentId, origin);
  });
  connect(view, &GeckoSessionView::loginFieldFocusChanged, this,
          [this](const QString &documentId, const QString &origin, bool focused,
                 const QPoint &anchorPos, int fieldHeight) {
    if (privateBrowsing_ || !view_ || documentId != view_->documentId()) return;
    if (!focused || !engineActive_ || !isVisible()) {
      emit loginFieldFocusChanged(documentId, origin, false, QPoint{}, 0);
      return;
    }
    const qreal ratio = devicePixelRatioF() > 0 ? devicePixelRatioF() : 1.0;
    const QPoint local(qBound(0, qRound(anchorPos.x() / ratio), qMax(0, width() - 1)),
                       qBound(0, qRound(anchorPos.y() / ratio), qMax(0, height() - 1)));
    const int scaledHeight = qMax(0, qRound(fieldHeight / ratio));
    emit loginFieldFocusChanged(documentId, origin, true, mapToGlobal(local), scaledHeight);
  });
  connect(view, &GeckoSessionView::loginSubmitted, this,
          [this](const QString &documentId, const QString &origin,
                 const QString &username, const QString &password) {
    if (privateBrowsing_ || !view_ || documentId != view_->documentId()) return;
    emit loginSubmitted(documentId, origin, username, password);
  });
  connect(view, &GeckoSessionView::documentChanged, this, [this](const QString &) {
    if (!webApp_.installable) return;
    webApp_ = {};
    emit webAppChanged();
  });
  // The same rules for a text field's edit menu; its command is bound to the
  // reported menu and document (runContextMenuEdit).
  connect(view, &GeckoSessionView::editableContextMenuRequested, this,
          [this](const QString &documentId, const QString &menuId, int editFlags, const QPoint &position) {
    const auto current = [this, documentId, epoch = presentationEpoch_] {
      return view_ && epoch == presentationEpoch_ && documentId == view_->documentId() && engineActive_ && isVisible();
    };
    if (!current()) return;
    QTimer::singleShot(0, this, [this, current, documentId, menuId, editFlags, position] {
      if (!current()) return;
      editMenuId_ = menuId;
      editMenuDocument_ = documentId;
      const qreal ratio = devicePixelRatioF();
      const QPoint local(qBound(0, qRound(position.x() / ratio), qMax(0, width() - 1)),
                         qBound(0, qRound(position.y() / ratio), qMax(0, height() - 1)));
      emit editableContextMenuRequested(editFlags, mapToGlobal(local));
    });
  });
  connect(view, &GeckoSessionView::permissionRequested, this,
          [this](const QString &permissionId, const QString &kind, const QUrl &origin, const QString &documentId) {
    static const QMetaMethod requested = QMetaMethod::fromSignal(&GeckoEngineView::permissionRequested);
    // No browser window decides for this view: denied, never left waiting.
    if (!view_ || documentId != view_->documentId() || !isSignalConnected(requested)) {
      if (view_) view_->answerPermission(permissionId, false);
      return;
    }
    pendingPermissions_.insert(permissionId, documentId);
    emit permissionRequested(permissionId, kind, origin);
  });
  connect(view, &GeckoSessionView::permissionCancelled, this, [this](const QString &permissionId) {
    if (pendingPermissions_.remove(permissionId)) emit permissionCancelled(permissionId);
  });
  connect(view, &GeckoSessionView::loadStarted, this, &EngineView::loadStarted);
  connect(view, &GeckoSessionView::loadFinished, this, &EngineView::loadFinished);
  connect(view, &GeckoSessionView::loadProgress, this, &EngineView::loadProgress);
  connect(view, &GeckoSessionView::audibleChanged, this, &EngineView::audibleChanged);
  connect(view, &GeckoSessionView::mediaPlayingChanged, this, &GeckoEngineView::mediaPlayingChanged);
  // fullscreen-v1: the page's element fullscreen takes the browser window
  // (BrowserWindow lets only the shown tab enter; the host checks it too).
  connect(view, &GeckoSessionView::fullScreenChanged, this, [this](bool on) {
    if (on && (!engineActive_ || !isVisible())) {
      exitFullScreen();
      return;
    }
    emit fullScreenRequested(on);
  });
  connect(view, &GeckoSessionView::resourceLifecycleChanged, this, [this] {
    // Native discard temporarily thaws a frozen page to flush/unload it.
    // That intermediate step is part of the same acknowledged transition.
    if (lifecyclePending_ && lifecycleTarget_ == TabLifecycleState::Discarded &&
        lifecycleState() == TabLifecycleState::Active) return;
    if (!lifecyclePending_ || view_->snapshot().value(QStringLiteral("lifecycleSerial")).toInteger() >= lifecycleSerial_)
      emit lifecycleStateChanged(lifecycleState());
  });
  connect(view, &GeckoSessionView::webProcessTerminated, this, &EngineView::webProcessTerminated);
  connect(view, &GeckoSessionView::windowCloseRequested, this, &EngineView::windowCloseRequested);
  connect(view, &GeckoSessionView::lifecycleStateChanged, this, [this](GeckoSessionView::State state) {
    if (state == GeckoSessionView::State::Lost || state == GeckoSessionView::State::Crashed ||
        state == GeckoSessionView::State::Closed) {
      extensionAction_ = {};
      emit extensionActionChanged();
      invalidatePermissions();
    }
    if (state == GeckoSessionView::State::Lost) setStatus(QStringLiteral("Gecko stopped. Restart DaliNira to use Gecko again."));
    else if (state == GeckoSessionView::State::Crashed) setStatus(QStringLiteral("This page crashed. Reload to recover it."));
    else if (state != GeckoSessionView::State::Closed) setStatus({});
  });
  if (isWebUrl(view->url()) || isExtensionPageUrl(view->url())) emit urlChanged(view->url());
  if (!view->title().isEmpty()) emit titleChanged(view->title());
  if (!view->extensionAction().isEmpty()) {
    extensionAction_ = view->extensionAction();
    emit extensionActionChanged();
  }
  if (inactiveMediaSuspended_) applyInactiveMediaState();
  if (inactiveMediaSuspended_ || audioMuted_) applyAudioMute();
  if (engineActive_) present();
  flush();
  publishNewTab();
}

void GeckoEngineView::clickExtensionAction() {
  if (!view_ || !engineActive_ || !extensionAction_.value(QStringLiteral("enabled")).toBool()) return;
  if (hasFocus()) {
    if (backend_) backend_->surfaceFor(this)->focusPage(this);
  } else {
    setFocus(Qt::PopupFocusReason);
  }
  backend_->session()->submit(QStringLiteral("extension_action_click"), {{QStringLiteral("tabId"), view_->tabId()}});
}

void GeckoEngineView::run(Command command) {
  queue_.append(std::move(command));
  if (view_) flush();
}

void GeckoEngineView::flush() {
  while (view_ && !queue_.isEmpty()) queue_.takeFirst()(view_);
}

QUrl GeckoEngineView::url() const {
  if (view_ && (isWebUrl(view_->url()) || isExtensionPageUrl(view_->url()) ||
                view_->snapshot().value("internalPage") == QLatin1String("newtab"))) return view_->url();
  // A pending named load is not evidence of an internal document.
  return requestedUrl_.scheme() == QLatin1String("dalinira") ? QUrl{} : requestedUrl_;
}

QUrl GeckoEngineView::documentUrl() const {
  if (!view_) return {};
  const QUrl url = view_->url();
  return isWebUrl(url) || isExtensionPageUrl(url) || view_->snapshot().value("internalPage") == QLatin1String("newtab")
      ? url : QUrl{};
}

GeckoRequest *GeckoEngineView::answerNetwork(const QString &id, const QString &action, const QString &redirectUrl) {
  return view_ ? view_->answerNetwork(id, action, redirectUrl) : nullptr;
}

QString GeckoEngineView::title() const { return view_ ? view_->title() : QString(); }

QIcon GeckoEngineView::icon() const { return view_ ? view_->icon() : QIcon(); }

void GeckoEngineView::setZoomFactor(qreal factor) {
  // Gecko's range (zoom.minPercent/maxPercent).
  const qreal clamped = std::clamp(factor, 0.3, 5.0);
  zoom_ = clamped;
  const quint64 request = ++zoomRequest_;
  run([this, clamped, request](GeckoSessionView *view) {
    GeckoRequest *reply = view->setZoom(clamped);
    connect(reply, &GeckoRequest::finished, this, [this, request](const QString &status, const QJsonObject &result) {
      if (request != zoomRequest_) return;  // a newer zoom follows
      if (status == QLatin1String("completed") && result.value(QStringLiteral("zoom")).isDouble())
        appliedZoom_ = result.value(QStringLiteral("zoom")).toDouble();
      zoom_ = appliedZoom_;
    });
    return reply;
  });
}

void GeckoEngineView::findText(const QString &text, bool forward, bool caseSensitive) {
  const qint64 sequence = ++findSequence_;
  if (!view_ || text.isEmpty() || text.size() > 1024) {
    emit findResultFound(0, 0);
    return;
  }
  // The same search again moves to the next (previous) match; a new one
  // starts from the current position.
  const bool again = text == findText_ && caseSensitive == findCaseSensitive_;
  findText_ = text;
  findCaseSensitive_ = caseSensitive;
  view_->find(text, !forward, caseSensitive, again, sequence);
}

void GeckoEngineView::clearFind() {
  ++findSequence_;
  findText_.clear();
  if (view_) view_->clearFind();
}

bool GeckoEngineView::hasCurrentPermission(const QString &permissionId) const {
  return view_ && !view_->documentId().isEmpty() &&
         pendingPermissions_.value(permissionId) == view_->documentId();
}

void GeckoEngineView::invalidatePermissions() {
  const auto ids = pendingPermissions_.keys();
  pendingPermissions_.clear();
  for (const QString &id : ids) {
    if (view_) view_->answerPermission(id, false);
    emit permissionCancelled(id);
  }
}

void GeckoEngineView::answerPermission(const QString &permissionId, bool grant, bool remember) {
  const bool current = hasCurrentPermission(permissionId);
  if (view_ && pendingPermissions_.remove(permissionId))
    view_->answerPermission(permissionId, grant && current, remember && current);
}
bool GeckoEngineView::isLoading() const { return view_ && view_->isLoading(); }
bool GeckoEngineView::canGoBack() const { return view_ && view_->canGoBack(); }
bool GeckoEngineView::canGoForward() const { return view_ && view_->canGoForward(); }
bool GeckoEngineView::isAudible() const { return view_ && view_->isAudible(); }
bool GeckoEngineView::isMediaPlaying() const { return view_ && view_->isMediaPlaying(); }
void GeckoEngineView::requestContextMenu(const QPoint &position, bool shift) {
  if (!view_ || !backend_ || !backend_->session()->supportsContextMenu() || !engineActive_ ||
      !isVisible() || !rect().contains(position) || !isWebUrl(documentUrl())) return;
  backend_->session()->submit(QStringLiteral("request_context_menu"),
      {{"tabId", view_->tabId()}, {"documentId", view_->documentId()},
       {"x", qRound(position.x() * devicePixelRatioF())},
       {"y", qRound(position.y() * devicePixelRatioF())}, {"shift", shift}});
}
void GeckoEngineView::requestWebAppIcon(std::function<void(const QImage &)> callback) {
  if (!callback) return;
  if (!view_ || closing_ || moving_ || !backend_ || !backend_->session()->supportsWebApp() || !webApp_.installable ||
      view_->documentId().isEmpty()) {
    callback(QImage());
    return;
  }
  const QString document = view_->documentId();
  const QPointer<GeckoSessionView> source = view_;
  const QPointer<GeckoEngineView> self = this;
  auto *request = backend_->session()->submit(QStringLiteral("web_app_icon"),
      {{"tabId", view_->tabId()}, {"documentId", document}});
  connect(request, &GeckoRequest::finished, request,
          [self, source, document, callback = std::move(callback)](const QString &status, const QJsonObject &result) {
    const QJsonObject data = result.value(QStringLiteral("data")).toObject();
    QImage image;
    if (self && source && self->view_ == source && source->documentId() == document &&
        status == QLatin1String("completed") && data.value(QStringLiteral("documentId")).toString() == document) {
      const QByteArray base64 = data.value(QStringLiteral("png")).toString().toLatin1();
      // The host sends at most a 48 KiB PNG (base64 a third larger).
      if (!base64.isEmpty() && base64.size() <= 66 * 1024) {
        const QByteArray png = QByteArray::fromBase64(base64, QByteArray::AbortOnBase64DecodingErrors);
        if (png.startsWith("\x89PNG\r\n\x1a\n")) image = QImage::fromData(png, "PNG");
        if (image.width() > 512 || image.height() > 512) image = QImage();
      }
    }
    callback(image);
  });
}

void GeckoEngineView::runContextMenuEdit(const QString &command) {
  static const QStringList commands{QStringLiteral("undo"), QStringLiteral("cut"), QStringLiteral("copy"),
                                    QStringLiteral("paste"), QStringLiteral("delete"), QStringLiteral("selectAll")};
  const QString menuId = std::exchange(editMenuId_, QString());
  const QString documentId = std::exchange(editMenuDocument_, QString());
  if (!view_ || !backend_ || !backend_->session()->supportsContextMenuEdit() || !commands.contains(command) ||
      menuId.isEmpty() || documentId != view_->documentId()) return;
  backend_->session()->submit(QStringLiteral("context_menu_edit"),
      {{"tabId", view_->tabId()}, {"documentId", documentId}, {"menuId", menuId}, {"command", command}});
}
qint64 GeckoEngineView::contentProcessId() const { return view_ ? view_->contentProcessId() : 0; }
void GeckoEngineView::exitFullScreen() {
  if (!view_ || !backend_ || !backend_->session()->supportsFullscreen()) return;
  backend_->session()->submit(QStringLiteral("exit_fullscreen"), {{"tabId", view_->tabId()}});
}

void GeckoEngineView::load(const QUrl &url) {
  emit contextMenuDismissRequested();
  ++presentationEpoch_;  // Pending grants cannot outlive a navigation intent.
  requestedUrl_ = url;
  if (url.scheme() == QLatin1String("dalinira") && url.host() == QLatin1String("newtab") && (url.path().isEmpty() || url.path() == QLatin1String("/")) && url.query().isEmpty() && url.fragment().isEmpty() && url.userName().isEmpty() && url.password().isEmpty() && url.port(-1)==-1) {
    diagnoseNewTab("requested");
    emit newTabRequested();
    // Once settled: is the New Tab document there, and is it presented?
    QTimer::singleShot(1500, this, [this, url] {
      if (requestedUrl_ == url) diagnoseNewTab("settled", backend_ && engineActive_
          ? QString::fromUtf8(QJsonDocument(backend_->surfaceFor(this)->inspect()).toJson(QJsonDocument::Compact)) : QString());
    });
    return;
  }
  pendingNewTab_.clear();
  if (!isWebUrl(url) && !isWebSourceUrl(url)) {
    // Only the exact New Tab route above has an internal-page implementation.
    // Other schemes are never forwarded to the Gecko host.
    if (url.scheme() != QLatin1String("dalinira")) {
      qCWarning(lcGeckoView) << "Gecko opens http and https pages only:" << url.scheme();
      emit loadFinished(false);
    }
    return;
  }
  if (!view_ && !creating_ && queue_.isEmpty() && initialUrl_.isEmpty()) {
    initialUrl_ = url;  // goes with the host tab's creation; later ones wait
    return;
  }
  navigate(QStringLiteral("load_url"), {{"url", url.toString(QUrl::FullyEncoded)}});
}

void GeckoEngineView::prepareNewTab(const QByteArray &markup,const QJsonObject &state){pendingNewTab_=markup;newTabState_=state;newTabRetries_=0;newTabStaleDocument_.clear();publishNewTab();}
void GeckoEngineView::publishNewTab(){
  if(pendingNewTab_.isEmpty()||newTabLoading_||!view_||view_->documentId().isEmpty()||!backend_)return;
  // Refused as stale: only for the document the host reports next.
  if(!newTabStaleDocument_.isEmpty()&&view_->documentId()==newTabStaleDocument_)return;
  if(!backend_->session()->supportsInternalDocuments()){setStatus(QStringLiteral("This host does not support DaliNira New Tab."));return;}
  QString error;const QString bundle=backend_->session()->publishNewTab(pendingNewTab_,&error);
  if(bundle.isEmpty()){diagnoseNewTab("bundle-failed",error);setStatus(error);pendingNewTab_.clear();emit loadFinished(false);return;}
  const QByteArray markup=pendingNewTab_;const QString document=view_->documentId();const QUrl intent=requestedUrl_;
  pendingNewTab_.clear();newTabLoading_=true;
  diagnoseNewTab("load-sent");
  qCInfo(lcGeckoStartupView) << "DNG-T newtab-load-sent" << QDateTime::currentMSecsSinceEpoch();
  auto *request=view_->loadNewTab(bundle,newTabState_);
  connect(request,&GeckoRequest::finished,this,[this,markup,document,intent](const QString &status,const QJsonObject &result){
    newTabLoading_=false;
    qCInfo(lcGeckoStartupView) << "DNG-T newtab-load-done" << QDateTime::currentMSecsSinceEpoch() << status;
    if(status!=QLatin1String("completed")){
      const QString code=result.value("code").toString(status);
      // A fresh host tab replaces its placeholder about:blank on its own: a
      // load bound to the replaced document is refused by the host (its
      // document check stays as it is) and goes again for the next one,
      // unless the user asked for something else meanwhile.
      const bool retry=code==QLatin1String("stale-document")&&pendingNewTab_.isEmpty()&&requestedUrl_==intent&&
                       newTabRetries_<2&&view_&&!closing_&&!moving_;
      diagnoseNewTab("load-refused",code+(retry?QStringLiteral(" (sent again for the next document)"):QString()));
      if(retry){++newTabRetries_;pendingNewTab_=markup;newTabStaleDocument_=document;}
      else{setStatus(QStringLiteral("New Tab failed: ")+code);emit loadFinished(false);}
    }else{newTabStaleDocument_.clear();}
    publishNewTab();});
}

void GeckoEngineView::diagnoseNewTab(const char *point, const QString &detail) {
  static int lines = 0;  // a bounded trace per process, for the terminal
  if (++lines > 80) return;
  const QJsonObject snapshot = view_ ? view_->snapshot() : QJsonObject();
  const bool presenting = backend_ && backend_->surfaceFor(this)->isPresenting(this);
  const QWidget *page = parentWidget();
  qWarning().noquote().nospace()
      << "DNG-NEWTAB-DIAG " << point << " hostTab=" << (view_ ? view_->tabId() : QStringLiteral("-"))
      << " document=" << (view_ ? view_->documentId() : QString()) << " internalPage="
      << snapshot.value(QStringLiteral("internalPage")).toString() << " documentURI="
      << snapshot.value(QStringLiteral("documentURI")).toString().left(64) << " active=" << engineActive_
      << " visible=" << isVisible() << " view=" << width() << 'x' << height() << '+' << x() << '+' << y()
      << " page=" << (page ? page->width() : 0) << 'x' << (page ? page->height() : 0)
      << " presenting=" << presenting << " status=\"" << status_ << '"'
      << (detail.isEmpty() ? QString() : QStringLiteral(" ") + detail);
}
bool GeckoEngineView::showsNewTab() const {
  // Same recognition as load(): dalinira://newtab with an empty or "/" path only.
  if (requestedUrl_.scheme() != QLatin1String("dalinira") || requestedUrl_.host() != QLatin1String("newtab") ||
      !(requestedUrl_.path().isEmpty() || requestedUrl_.path() == QLatin1String("/"))) return false;
  if (newTabLoading_ || !pendingNewTab_.isEmpty()) return true;
  return view_ && view_->snapshot().value(QStringLiteral("internalPage")) == QLatin1String("newtab");
}
void GeckoEngineView::updateNewTabState(const QJsonObject &state){
 newTabState_=state;
 if(view_&&view_->snapshot().value("internalPage")==QLatin1String("newtab"))view_->updateNewTabState(view_->snapshot().value("internalInstance").toString(),state);
}
void GeckoEngineView::deliverNewTabSuggestions(qint64 requestId,const QString &query,const QJsonArray &rows){
 if(!view_||!engineActive_||view_->snapshot().value("internalPage")!=QLatin1String("newtab"))return;
 view_->newTabSuggestions(view_->snapshot().value("internalInstance").toString(),requestId,query,rows);
}
void GeckoEngineView::commitNewTabAction(const QJsonObject &event,const QJsonObject &effect,std::function<void()> committed){
 if(!view_||!backend_||!engineActive_||!activationConfirmed_||!isVisible()||event.value("documentId").toString()!=view_->documentId()||event.value("instance")!=view_->snapshot().value("internalInstance"))return;
 const quint64 generation=backend_->session()->generation(), presentation=presentationEpoch_;
 auto *request=view_->commitNewTabAction(event,effect);
 connect(request,&GeckoRequest::finished,this,[this,generation,presentation,event,effect,committed](const QString &status,const QJsonObject &result){
  if(status!=QLatin1String("completed")||!backend_||backend_->session()->generation()!=generation||presentationEpoch_!=presentation||!view_||result.value("documentId")!=event.value("documentId")||result.value("instance")!=event.value("instance")||result.value("actionId")!=event.value("actionId")||result.value("revision")!=event.value("revision"))return;
  if(effect.value("kind")==QLatin1String("preference")&&engineActive_&&isVisible()&&view_->documentId()==event.value("documentId").toString()&&view_->snapshot().value("internalInstance")==event.value("instance")&&activationConfirmed_&&committed)committed();
 });
}
void GeckoEngineView::navigate(const QString &type, QJsonObject fields) {
  run([this, type, fields](GeckoSessionView *view) mutable {
    const QPointer<GeckoEngineView> self(this);
    const QPointer<GeckoSessionView> source(view);
    const QString document = view->documentId();
    const quint64 generation = view->generation(), intent = presentationEpoch_;
    if (!document.isEmpty()) fields.insert(QStringLiteral("documentId"), document);
    fields.insert(QStringLiteral("tabId"), view->tabId());
    auto *request = backend_->session()->submit(type, fields);
    connect(request, &GeckoRequest::finished, this,
        [self, source, document, generation, intent, type, fields](const QString &status, const QJsonObject &result) mutable {
      if (status != QLatin1String("rejected") || result.value("code") != QLatin1String("beforeunload-navigation-blocked")) return;
      const auto current = [&] {
        return self && source && self->backend_ && self->view_ == source &&
            self->engineActive_ && !self->closing_ && !self->moving_ &&
            self->presentationEpoch_ == intent && source->generation() == generation && self->backend_->session()->generation() == generation && source->documentId() == document;
      };
      if (!current()) return;
      const bool leave = self->backend_->confirmDiscard(self, self->title());
      if (!leave || !current()) return;
      fields.insert(QStringLiteral("discard"), true);
      self->backend_->session()->submit(type, fields);  // same document, after explicit native confirmation
    });
    return request;
  });
}

void GeckoEngineView::reload() {
  emit contextMenuDismissRequested();
  ++presentationEpoch_;
  if (view_ && view_->lifecycleState() == GeckoSessionView::State::Crashed)
    run([](GeckoSessionView *view) { return view->recoverDocument(); });
  else navigate(QStringLiteral("reload"));
}
void GeckoEngineView::stop() {
  ++presentationEpoch_;
  if (view_) view_->stop();
}
void GeckoEngineView::back() {
  emit contextMenuDismissRequested();
  ++presentationEpoch_;
  navigate(QStringLiteral("back"));
}
void GeckoEngineView::forward() {
  emit contextMenuDismissRequested();
  ++presentationEpoch_;
  navigate(QStringLiteral("forward"));
}

void GeckoEngineView::setEngineActive(bool active) {
  if (!active) emit contextMenuDismissRequested();
  if (engineActive_ != active) { ++presentationEpoch_; activationConfirmed_ = false; }
  engineActive_ = active;
  if (!active) syncInactivePresentation();
  if (active && (lifecycleState() != TabLifecycleState::Active ||
      (lifecyclePending_ && lifecycleTarget_ != TabLifecycleState::Active))) cancelLifecycleTransition();
  if (active) present();
  update();
}

void GeckoEngineView::present() {
  if (!backend_ || !engineActive_ || closing_ ||
      backend_->session()->state() != GeckoSession::State::Ready) return;
  if (view_ && (view_->generation() != backend_->session()->generation() ||
      view_->lifecycleState() == GeckoSessionView::State::Closed ||
      view_->lifecycleState() == GeckoSessionView::State::Lost)) return;
  // multi-window-v1: this browser window's display window (bound on first use).
  backend_->hostWindowFor(window(), privateBrowsing_);
  GeckoPresentationSurface *surface = backend_->surfaceFor(this);
  surface->present(this);
  // Qt's focus may have reached this view before it showed the page (a tab
  // switch hides the old view first).
  if (hasFocus()) surface->focusPage(this);
  if (view_ && (!activationConfirmed_ || view_->lifecycleState() != GeckoSessionView::State::Active) && !activationRequest_) {
    const quint64 epoch = presentationEpoch_;
    auto *request = view_->setEngineActive(true);
    activationRequest_ = request;
    connect(request, &GeckoRequest::finished, this, [this, epoch, request](const QString &status, const QJsonObject &) {
      if (activationRequest_ == request) activationRequest_.clear();
      if (epoch == presentationEpoch_ && engineActive_ && status == QLatin1String("completed")) {
        activationConfirmed_ = true;
        // The host selection can complete after the sidebar changed layout.
        if (backend_) backend_->surfaceFor(this)->present(this);
      }
      if (epoch != presentationEpoch_ && engineActive_) present();
    });
  }
}

bool GeckoEngineView::canTransfer() const {
  return backend_ && backend_->session()->supportsTabMove() && view_ && !moving_ && !closing_ && !creating_ &&
         !isCrashed() && !view_->documentId().isEmpty() &&
         view_->lifecycleState() != GeckoSessionView::State::Closed && view_->lifecycleState() != GeckoSessionView::State::Lost;
}

void GeckoEngineView::moveToWindow(QWidget *destination, std::function<void(bool, const QString &)> done) {
  if (!backend_ || !backend_->session()->supportsTabMove()) { done(false, QStringLiteral("tab-move-feature-required")); return; }
  if (!destination || destination == window()) { done(false, QStringLiteral("same-window")); return; }
  if (!canTransfer()) { done(false, QStringLiteral("tab-busy")); return; }
  const QString windowId = backend_->hostWindowFor(destination, privateBrowsing_);
  if (windowId.isEmpty()) { done(false, QStringLiteral("no-window")); return; }
  moving_ = true;
  QPointer<GeckoEngineView> self(this);
  QPointer<QWidget> target(destination);
  auto finished = std::make_shared<bool>(false);
  auto finish = [self, finished, done](bool moved, const QString &code) {
    if (*finished) return;
    *finished = true;
    if (self) self->moving_ = false;
    done(moved && self, code);
  };
  // The move itself, bound to the document DaliNira shows now.
  auto send = [self, target, windowId, finish] {
    if (!self || !target || !self->view_) { finish(false, QStringLiteral("gone")); return; }
    GeckoRequest *request = self->view_->moveToWindow(windowId, true);
    if (!request) { finish(false, QStringLiteral("gone")); return; }
    connect(request, &GeckoRequest::finished, self.data(), [self, windowId, finish](const QString &status, const QJsonObject &result) {
      const bool moved = status == QLatin1String("completed") && self && self->view_ && self->view_->windowId() == windowId;
      finish(moved, moved ? QString() : result.value(QStringLiteral("code")).toString(status));
    });
  };
  if (backend_->isHostWindowReady(destination)) {
    send();
    return;
  }
  // The destination's display window is still opening.
  auto ready = std::make_shared<QMetaObject::Connection>(), failed = std::make_shared<QMetaObject::Connection>();
  *ready = connect(backend_, &GeckoBackend::hostWindowReady, this, [target, send, ready, failed](QWidget *window) {
    if (window != target) return;
    disconnect(*ready);
    disconnect(*failed);
    send();
  });
  *failed = connect(backend_, &GeckoBackend::hostWindowFailed, this, [target, finish, ready, failed](QWidget *window, const QString &why) {
    if (window != target) return;
    disconnect(*ready);
    disconnect(*failed);
    finish(false, why);
  });
}

// The host moved this tab to another display window: the old window's surface
// lets go of it, its presentation starts over in the new one, and find in page
// (ended by the move in the host) starts over too.
void GeckoEngineView::onWindowChanged() {
  if (backend_) backend_->surfaceFor(this)->release(this);
  ++presentationEpoch_;
  activationConfirmed_ = false;
  findText_.clear();
  ++findSequence_;
}

void GeckoEngineView::requestClose(std::function<void(bool allowed)> done) {
  requestCloseForDocument({}, std::move(done));
}

void GeckoEngineView::requestCloseForDocument(const QString &requiredDocument, std::function<void(bool allowed)> done) {
  // Never while the tab moves: it closes once it is settled in its window.
  if (moving_) { done(false); return; }
  const auto gone = [this] {
    return (view_ && view_->lifecycleState() == GeckoSessionView::State::Closed) ||
           (backend_ && !backend_->session()->hostIsRunning() &&
            (backend_->session()->state() == GeckoSession::State::Disconnected ||
             backend_->session()->state() == GeckoSession::State::Stopped));
  };
  if (gone()) { done(requiredDocument.isEmpty()); return; }
  // No observed document yet, or another close is pending: no permission.
  if (!view_ || closing_ || !backend_ || view_->documentId().isEmpty()) { done(false); return; }
  if (!requiredDocument.isEmpty() && view_->documentId() != requiredDocument) { done(false); return; }
  closing_ = true;
  QPointer<GeckoEngineView> self(this);
  QPointer<GeckoSessionView> target(view_);
  const quint64 generation = target->generation();
  const QString document = target->documentId();
  const bool retryStale = requiredDocument.isEmpty();
  auto answered = std::make_shared<bool>(false);
  auto finish = [self, target, generation, answered, done, retryStale](bool allowed) {
    if (!self || *answered) return;
    *answered = true;
    self->closing_ = false;
    done(allowed && self->view_ == target && target && target->generation() == generation &&
         self->backend_ && self->backend_->session()->generation() == generation &&
         (target->lifecycleState() == GeckoSessionView::State::Closed ||
          (retryStale && target->lifecycleState() == GeckoSessionView::State::Lost &&
           !self->backend_->session()->hostIsRunning())));
  };
  auto awaitClosure = [self, target, finish] {
    if (!self || !target) return;
    if (target->lifecycleState() == GeckoSessionView::State::Closed) { finish(true); return; }
    connect(target, &GeckoSessionView::lifecycleStateChanged, self.data(),
            [finish](GeckoSessionView::State state) {
      if (state == GeckoSessionView::State::Closed) finish(true);
      else if (state == GeckoSessionView::State::Lost) finish(false);
    });
    QTimer::singleShot(5000, self.data(), [finish] { finish(false); });
  };
  // The plain close names the document Qt observed. When the host refuses it
  // as stale because the tab moved on to a document Qt had not observed yet
  // (the internal New Tab replacing about:blank right after Ctrl+T), it is sent
  // once more, for the document the host named and only after Qt observed it:
  // the same guarded close, with the host's beforeunload check, now bound to
  // that document. Any other document, no observation in time, or a second
  // refusal denies the close.
  using Attempt = std::function<void(const QString &document, bool retried)>;
  auto attempt = std::make_shared<Attempt>();
  std::weak_ptr<Attempt> again = attempt;
  *attempt = [self, target, generation, finish, awaitClosure, again, retryStale](const QString &document, bool retried) {
    if (!self || !target) { finish(false); return; }
    GeckoRequest *request = target->close(false, document);
    if (!request) { finish(false); return; }
    connect(request, &GeckoRequest::finished, self.data(),
            [self, target, generation, document, retried, finish, awaitClosure, retryStale, keep = again.lock()](
                const QString &status, const QJsonObject &result) {
      if (!self) return;
      if (!target || self->view_ != target || target->generation() != generation) { finish(false); return; }
      const bool ceased = target->lifecycleState() == GeckoSessionView::State::Closed ||
          (self->backend_ && !self->backend_->session()->hostIsRunning() &&
           target->lifecycleState() == GeckoSessionView::State::Lost);
      if (ceased) { finish(true); return; }
      if (status == QLatin1String("completed")) { awaitClosure(); return; }
      const QString code = result.value(QStringLiteral("code")).toString();
      const QString current = result.value(QStringLiteral("documentId")).toString();
      if (retryStale && status == QLatin1String("rejected") && code == QLatin1String("stale-document") && !retried && keep &&
          !current.isEmpty() && current != document && target->lifecycleState() != GeckoSessionView::State::Lost &&
          (target->documentId() == document || target->documentId() == current)) {
        auto resolved = std::make_shared<bool>(false);
        auto watch = std::make_shared<QMetaObject::Connection>();
        auto settle = [self, target, generation, document, current, finish, keep, resolved, watch] {
          if (*resolved) return;
          const bool same = self && target && self->view_ == target && target->generation() == generation &&
                            target->lifecycleState() != GeckoSessionView::State::Lost;
          if (same && target->documentId() == document) return;  // not observed yet
          *resolved = true;
          QObject::disconnect(*watch);
          if (same && target->documentId() == current) (*keep)(current, true);
          else finish(false);
        };
        *watch = connect(target, &GeckoSessionView::documentChanged, self.data(), [settle](const QString &) { settle(); });
        QTimer::singleShot(2000, self.data(), [resolved, watch, finish] {
          if (*resolved) return;
          *resolved = true;
          QObject::disconnect(*watch);
          finish(false);
        });
        settle();
        return;
      }
      if (status != QLatin1String("rejected") || code != QLatin1String("beforeunload-confirmation-required") ||
          current != document || target->documentId() != document || !self->backend_) { finish(false); return; }
      // Confirmation may enter a nested loop, navigate, or delete this widget.
      const bool confirmed = self->backend_->confirmDiscard(self, self->title());
      if (!self) return;
      if (!confirmed || !target || self->view_ != target || target->generation() != generation ||
          target->documentId() != document || target->lifecycleState() == GeckoSessionView::State::Lost) {
        finish(false); return;
      }
      GeckoRequest *discard = target->close(true, document);
      if (!discard) { finish(false); return; }
      connect(discard, &GeckoRequest::finished, self.data(),
              [finish, awaitClosure](const QString &status, const QJsonObject &) {
        if (status == QLatin1String("completed")) awaitClosure();
        else finish(false);
      });
    });
  };
  (*attempt)(document, false);
}

namespace {
// The shared New Tab picture (normal windows only) and the views holding a
// snapshot, most recent last: memory stays bounded.
struct SnapshotCache {
  QImage newTab;
  std::vector<QPointer<GeckoEngineView>> order;
};
SnapshotCache &snapshotCache() {
  static SnapshotCache cache;
  return cache;
}
constexpr size_t kMaxViewSnapshots = 6;
}  // namespace

void GeckoEngineView::invalidateNewTabSnapshot() { snapshotCache().newTab = QImage(); }

Q_LOGGING_CATEGORY(lcTabFrames, "dalinira.gecko.tabframes", QtWarningMsg)

void GeckoEngineView::captureSnapshot() {
  if (!backend_) return;
  rememberPresentedFrame(backend_->surfaceFor(this)->lastFrameFor(this));
}

void GeckoEngineView::rememberPresentedFrame(const QImage &frame) {
  qCInfo(lcTabFrames) << "remember" << (view_ ? view_->tabId() : QString()) << "frame" << frame.size()
                      << "newTab" << sharesNewTabSnapshot();
  if (frame.isNull()) return;
  snapshot_ = frame;
  if (sharesNewTabSnapshot()) snapshotCache().newTab = frame;
  auto &order = snapshotCache().order;
  order.erase(std::remove_if(order.begin(), order.end(),
                             [this](const QPointer<GeckoEngineView> &v) { return !v || v == this; }),
              order.end());
  order.emplace_back(this);
  while (order.size() > kMaxViewSnapshots) {
    if (order.front()) order.front()->snapshot_ = QImage();
    order.erase(order.begin());
  }
}

void GeckoEngineView::paintEvent(QPaintEvent *event) {
  QPainter painter(this);
  painter.fillRect(event->rect(), QColor(18, 24, 32));
  const bool presenting = backend_ && backend_->surfaceFor(this)->isPresenting(this) &&
                          !backend_->surfaceFor(this)->presentationFailed();
  // Under (or instead of) the native page surface: this page's own last
  // frame, or for a New Tab page without one the last New Tab frame (same
  // background). Seen only while the surface is not mapped yet (tab switch).
  // A New Tab page prefers the newest New Tab frame (taken when the last New
  // Tab was left): same page, and its clock is closer to the current time
  // than this tab's own older frame (no hand jumping back).
  const bool useShared = sharesNewTabSnapshot() && !snapshotCache().newTab.isNull();
  const QImage &picture = useShared ? snapshotCache().newTab : snapshot_;
  if (!picture.isNull() && status_.isEmpty()) {
    qCInfo(lcTabFrames) << "paint" << (view_ ? view_->tabId() : QString()) << "shared" << useShared
                        << "presenting" << presenting;
    painter.drawImage(QRectF(rect()), picture);
    return;
  }
  qCInfo(lcTabFrames) << "paint" << (view_ ? view_->tabId() : QString()) << "no picture; newTab"
                      << sharesNewTabSnapshot() << "presenting" << presenting;
  if (presenting) return;
  QString text = status_;
  if (text.isEmpty() && backend_) {
    QWidget *owner = backend_->surfaceFor(this)->ownerWindow();
    text = owner && owner != window() ? QStringLiteral("Gecko (experimental) shows pages in one window only.")
                                      : backend_->surfaceFor(this)->status();
  }
  if (text.isEmpty()) return;
  painter.setPen(QColor(200, 210, 222));
  painter.drawText(rect().adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap, text);
}

void GeckoEngineView::resizeEvent(QResizeEvent *event) {
  EngineView::resizeEvent(event);
  if (backend_) backend_->surfaceFor(this)->viewResized(this);
}

void GeckoEngineView::focusInEvent(QFocusEvent *event) {
  EngineView::focusInEvent(event);
  if (backend_) backend_->surfaceFor(this)->focusPage(this);
}

void GeckoEngineView::hideEvent(QHideEvent *event) {
  emit contextMenuDismissRequested();
  captureSnapshot();  // while the page surface is still presented in this view
  // The page's window is unmapped with this view; while the page still holds
  // the keyboard, the window's top level takes it (otherwise X11 already gave
  // it to the nearest viewable window of DaliNira's).
  if (backend_) backend_->surfaceFor(this)->viewHidden(this);
  EngineView::hideEvent(event);
}

}  // namespace dalinira::engine
