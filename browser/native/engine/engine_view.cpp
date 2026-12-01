#include "engine/engine_view.h"
#include "desktop_tabs/tab_lifecycle_adapter.h"
#include "unsaved_input_script.h"
#include "reader_article_script.h"
#include "translate/translate_engine_script.h"
#include "translate/page_translation_operation.h"

namespace dalinira {
const char *unsavedInputScript() { return kDaliNiraUnsavedInputScript; }
}

namespace dalinira::engine {

void EngineView::requestTranslationOperation(const QString &operation, const QJsonObject &arguments,
                                              std::function<void(const QVariant &)> callback) {
  if (!callback) return;
  const QString script = pageTranslationOperationScript(operation, arguments);
  if (script.isEmpty()) { callback(QVariant{}); return; }
  runJavaScript(translateEngineScript());
  runJavaScript(script, std::move(callback));
}

void EngineView::checkUnsavedInput(std::function<void(std::optional<bool>)> callback) {
  if (!callback) return;
  runJavaScript(QString::fromUtf8(unsavedInputScript()), [callback = std::move(callback)](const QVariant &value) {
    callback(value.typeId() == QMetaType::Bool ? std::optional<bool>(value.toBool()) : std::nullopt);
  });
}

QString EngineView::readerArticleScript() { return QString::fromUtf8(kDaliNiraReaderArticleScript); }

void EngineView::requestReaderArticle(std::function<void(const QVariant &)> callback) {
  if (callback) runJavaScript(readerArticleScript(), std::move(callback));
}

void EngineView::requestSnapshot(std::function<void(const QImage &)> callback) {
  if (callback) callback(grab().toImage());
}

} // namespace dalinira::engine
