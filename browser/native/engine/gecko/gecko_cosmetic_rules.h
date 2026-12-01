#pragma once

// Pure data validation shared by the native Gecko plan builder and unit tests.
// This boundary requires Qt Core only; it never initializes a browser engine.
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

namespace dalinira::engine {

// Attributes a custom remove-attr may name: data-*, inline style and inline
// event handlers. Removing these never weakens a security attribute
// (sandbox, integrity, nonce, referrerpolicy, rel, allow, csp, src, href...).
inline bool geckoRemovableAttribute(const QString &name) {
  static const QRegularExpression allowed(QStringLiteral("\\A(data-[A-Za-z0-9_-]{1,64}|style|on[a-z]{2,30})\\z"));
  return allowed.match(name).hasMatch();
}

inline bool geckoRemovableClass(const QString &name) {
  static const QRegularExpression allowed(QStringLiteral("\\A[A-Za-z_][A-Za-z0-9_-]{0,63}\\z"));
  return allowed.match(name).hasMatch();
}

// One compiled procedural rule as the Gecko actor's fixed evaluator accepts
// it: known tasks with bounded string/number/pair arguments, nested has/not
// without further tasks, and a hiding, remove-attr or remove-class action.
// Anything else (matches-prop, style other than hiding, unknown tasks) is
// left out entirely: a partial rule could hide the wrong elements.
inline bool geckoProceduralRuleSupported(const QJsonObject &rule) {
  static const QSet<QString> stringTasks{QStringLiteral("has-text"), QStringLiteral("matches-path"),
      QStringLiteral("matches-media"), QStringLiteral("spath"), QStringLiteral("xpath"), QStringLiteral("shadow"),
      QStringLiteral("others"), QStringLiteral("watch-attr"), QStringLiteral("upward"), QStringLiteral("min-text-length")};
  static const QSet<QString> nestedTasks{QStringLiteral("has"), QStringLiteral("if"), QStringLiteral("not"), QStringLiteral("if-not")};
  static const QSet<QString> pairTasks{QStringLiteral("matches-css"), QStringLiteral("matches-css-before"),
      QStringLiteral("matches-css-after"), QStringLiteral("matches-attr")};
  const auto text = [](const QJsonValue &v, int max) { return v.isString() && v.toString().size() <= max; };
  if (rule.size() != 3 || !text(rule.value(QStringLiteral("selector")), 512) ||
      rule.value(QStringLiteral("selector")).toString().trimmed().isEmpty() || !rule.value(QStringLiteral("tasks")).isArray())
    return false;
  const QJsonArray tasks = rule.value(QStringLiteral("tasks")).toArray();
  if (tasks.size() > 8) return false;
  for (const QJsonValue &value : tasks) {
    const QJsonArray task = value.toArray();
    if (task.size() != 2 || !task.at(0).isString()) return false;
    const QString name = task.at(0).toString();
    const QJsonValue argument = task.at(1);
    if (name == QLatin1String("upward") || name == QLatin1String("min-text-length")) {
      if (!(argument.isDouble() && argument.toDouble() >= 0 && argument.toDouble() <= 64 &&
            argument.toDouble() == static_cast<double>(argument.toInt())) && !text(argument, 512)) return false;
    } else if (stringTasks.contains(name)) {
      if (!text(argument, 512)) return false;
    } else if (nestedTasks.contains(name)) {
      const QJsonObject nested = argument.toObject();
      if (!argument.isObject() || nested.size() != 2 || !text(nested.value(QStringLiteral("selector")), 512) ||
          nested.value(QStringLiteral("tasks")).toArray().size() != 0 || !nested.value(QStringLiteral("tasks")).isArray())
        return false;
    } else if (pairTasks.contains(name)) {
      const QJsonObject pair = argument.toObject();
      const QString key = name == QLatin1String("matches-attr") ? QStringLiteral("attr") : QStringLiteral("name");
      if (!argument.isObject() || pair.size() != 2 || !text(pair.value(key), 256) || !text(pair.value(QStringLiteral("value")), 512))
        return false;
    } else {
      return false;
    }
  }
  const QJsonArray action = rule.value(QStringLiteral("action")).toArray();
  const QString kind = action.at(0).toString();
  if (kind == QLatin1String("remove")) return action.size() == 1;  // applied as hiding
  if (action.size() != 2 || !action.at(1).isString()) return false;
  QString argument = action.at(1).toString();
  if (kind == QLatin1String("style"))
    return argument.remove(QLatin1Char(' ')).remove(QLatin1Char(';')).toLower() == QLatin1String("display:none!important");
  if (kind == QLatin1String("remove-attr")) return geckoRemovableAttribute(argument);
  if (kind == QLatin1String("remove-class")) return geckoRemovableClass(argument);
  return false;
}

}  // namespace dalinira::engine
