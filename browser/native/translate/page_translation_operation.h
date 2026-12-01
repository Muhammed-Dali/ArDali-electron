#pragma once

#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

// Script-engine fallback for the same closed operations as the Gecko actor.
// Arguments are JSON data; callers never supply a function or source string.
inline QString pageTranslationOperationScript(const QString &operation, const QJsonObject &arguments) {
  const QString lang = QString::fromUtf8(QJsonDocument(QJsonObject{{"lang", arguments.value("lang")}}).toJson(QJsonDocument::Compact));
  QString expression;
  if (operation == QLatin1String("detect")) expression = QStringLiteral("runtime.detect()");
  else if (operation == QLatin1String("extract")) expression = QStringLiteral("runtime.extractNodes(%1)").arg(lang);
  else if (operation == QLatin1String("pending")) expression = QStringLiteral("runtime.checkPendingMutations()");
  else if (operation == QLatin1String("apply")) expression = QStringLiteral("({ok:runtime.applyTranslations(%1)===true})")
    .arg(QString::fromUtf8(QJsonDocument(arguments.value("items").toArray()).toJson(QJsonDocument::Compact)));
  else if (operation == QLatin1String("observe")) expression = QStringLiteral("(runtime.startObserving(%1),{ok:true})").arg(lang);
  else if (operation == QLatin1String("restore")) expression = QStringLiteral("({ok:runtime.restoreOriginal()===true})");
  else if (operation == QLatin1String("reset")) expression = QStringLiteral("(runtime.reset(),{ok:true})");
  else return {};
  return QStringLiteral("(function(){const runtime=window.__daliniraTranslate;return runtime?JSON.stringify(%1):null;})()").arg(expression);
}
