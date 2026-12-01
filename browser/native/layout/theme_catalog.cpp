#include "layout/theme_catalog.h"

#include <QApplication>
#include <QJsonDocument>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QProxyStyle>
#include <QRegularExpression>
#include <QSettings>
#include <QStyleOption>
#include <QUuid>
#include <algorithm>
#include <cmath>

#include "i18n/i18n.h"
#include "layout/browser_layout.h"

namespace dalinira::theme {
namespace {

constexpr int kMaxCustomThemes = 24;
constexpr const char *kActiveThemeKey = "appearance/activeThemeId";
constexpr const char *kCustomThemesKey = "appearance/customThemes";

double linearChannel(double c) {
  return (c <= 0.03928) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
}

double relativeLuminance(const QColor &color) {
  const double r = linearChannel(color.redF());
  const double g = linearChannel(color.greenF());
  const double b = linearChannel(color.blueF());
  return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

QColor blend(const QColor &a, const QColor &b, double t) {
  const double clamped = std::clamp(t, 0.0, 1.0);
  return QColor::fromRgbF(
      a.redF() * (1.0 - clamped) + b.redF() * clamped,
      a.greenF() * (1.0 - clamped) + b.greenF() * clamped,
      a.blueF() * (1.0 - clamped) + b.blueF() * clamped);
}

QString normalizeHex(const QString &value, const QString &fallback) {
  const QString trimmed = value.trimmed().toLower();
  if (isValidHexColor(trimmed)) return trimmed;
  return fallback;
}

ThemeDefinition makePreset(const char *id,
                           const char *nameKey,
                           const char *category,
                           const char *accent,
                           const char *accentSecondary,
                           const char *background,
                           const char *text,
                           const char *card,
                           const char *border,
                           const char *gradStart,
                           const char *gradEnd) {
  ThemeDefinition d;
  d.id = QString::fromLatin1(id);
  d.nameKey = QString::fromLatin1(nameKey);
  d.name = d.id;
  d.category = QString::fromLatin1(category);
  d.accent = QString::fromLatin1(accent);
  d.accentSecondary = QString::fromLatin1(accentSecondary);
  d.background = QString::fromLatin1(background);
  d.text = QString::fromLatin1(text);
  d.card = QString::fromLatin1(card);
  d.border = QString::fromLatin1(border);
  d.gradientStart = QString::fromLatin1(gradStart);
  d.gradientEnd = QString::fromLatin1(gradEnd);
  d.builtin = true;
  return d;
}

void persistCustomThemes(const QVector<ThemeDefinition> &themes) {
  QJsonArray arr;
  for (const auto &t : themes) {
    QJsonObject o;
    o.insert(QStringLiteral("id"), t.id);
    o.insert(QStringLiteral("name"), t.name);
    o.insert(QStringLiteral("accent"), t.accent);
    o.insert(QStringLiteral("accentSecondary"), t.accentSecondary);
    o.insert(QStringLiteral("background"), t.background);
    o.insert(QStringLiteral("text"), t.text);
    o.insert(QStringLiteral("card"), t.card);
    o.insert(QStringLiteral("border"), t.border);
    o.insert(QStringLiteral("gradientStart"), t.gradientStart);
    o.insert(QStringLiteral("gradientEnd"), t.gradientEnd);
    arr.append(o);
  }
  QSettings s;
  s.setValue(QString::fromLatin1(kCustomThemesKey),
             QJsonDocument(arr).toJson(QJsonDocument::Compact));
  s.sync();
}

}  // namespace

QString ThemeDefinition::displayName() const {
  if (!nameKey.isEmpty()) {
    const QString localized = I18n::text(nameKey);
    if (!localized.isEmpty() && localized != nameKey) return localized;
  }
  return name;
}

QString ThemeDefinition::swatchCss() const {
  if (!gradientStart.isEmpty() && !gradientEnd.isEmpty() &&
      gradientStart.compare(gradientEnd, Qt::CaseInsensitive) != 0) {
    return QStringLiteral("linear-gradient(135deg,%1,%2)").arg(gradientStart, gradientEnd);
  }
  return accent;
}

QJsonObject ThemeDefinition::toJson() const {
  return QJsonObject{
      {QStringLiteral("id"), id},
      {QStringLiteral("name"), displayName()},
      {QStringLiteral("category"), category},
      {QStringLiteral("accent"), accent},
      {QStringLiteral("accentSecondary"), accentSecondary},
      {QStringLiteral("background"), background},
      {QStringLiteral("text"), text},
      {QStringLiteral("card"), card},
      {QStringLiteral("border"), border},
      {QStringLiteral("gradientStart"), gradientStart},
      {QStringLiteral("gradientEnd"), gradientEnd},
      {QStringLiteral("custom"), !builtin},
  };
}

QJsonObject ResolvedThemePalette::toNewTabJson() const {
  return QJsonObject{
      {QStringLiteral("id"), id},
      {QStringLiteral("name"), name},
      {QStringLiteral("category"), category},
      {QStringLiteral("isDefault"), isDefault},
      {QStringLiteral("custom"), custom},
      {QStringLiteral("accent"), accent.name(QColor::HexRgb)},
      {QStringLiteral("accentSecondary"), accentSecondary.name(QColor::HexRgb)},
      {QStringLiteral("background"), windowBg.name(QColor::HexRgb)},
      {QStringLiteral("text"), text.name(QColor::HexRgb)},
      {QStringLiteral("card"), cardBg.name(QColor::HexRgb)},
      {QStringLiteral("border"), border.name(QColor::HexRgb)},
      {QStringLiteral("gradientStart"), gradientStart.name(QColor::HexRgb)},
      {QStringLiteral("gradientEnd"), gradientEnd.name(QColor::HexRgb)},
  };
}

bool isValidHexColor(const QString &hex) {
  static const QRegularExpression re(QStringLiteral("\\A#[0-9a-fA-F]{6}\\z"));
  return re.match(hex).hasMatch();
}

bool isValidThemeId(const QString &id) {
  static const QRegularExpression re(QStringLiteral("\\A[a-z0-9-]{1,48}\\z"));
  return re.match(id).hasMatch();
}

const QVector<ThemeDefinition> &builtinThemes() {
  static const QVector<ThemeDefinition> presets = {
      // A. Classic (6)
      makePreset("default", "newtab.theme_default", "classic",
                 "#58a6c7", "#8ab4f8", "#1c1b22", "#edf4fb", "#2b2a33", "#3c4043", "#1d4ed8", "#38bdf8"),
      makePreset("midnight-black", "newtab.theme_midnight_black", "classic",
                 "#94a3b8", "#cbd5e1", "#090b10", "#f8fafc", "#121620", "#272d3a", "#090b10", "#1e2430"),
      makePreset("dark-gray", "newtab.theme_dark_gray", "classic",
                 "#a1a1aa", "#d4d4d8", "#23252a", "#f4f4f5", "#2e3138", "#434752", "#27272a", "#52525b"),
      makePreset("light-gray", "newtab.theme_light_gray", "classic",
                 "#64748b", "#475569", "#e5e9f0", "#1e293b", "#f1f5f9", "#cbd5e1", "#cbd5e1", "#94a3b8"),
      makePreset("pure-white", "newtab.theme_pure_white", "classic",
                 "#2563eb", "#3b82f6", "#ffffff", "#0f172a", "#f8fafc", "#d8e0ea", "#ffffff", "#e2e8f0"),
      makePreset("midnight-blue", "newtab.theme_midnight_blue", "classic",
                 "#60a5fa", "#38bdf8", "#0d1b2a", "#edf4fb", "#16263c", "#2c4464", "#0f172a", "#1e3a8a"),

      // B. Colorful (14)
      makePreset("purple", "newtab.theme_purple", "colorful",
                 "#a855f7", "#c084fc", "#1f1330", "#f5f3ff", "#2c1b45", "#4c2f73", "#581c87", "#9333ea"),
      makePreset("lavender", "newtab.theme_lavender", "colorful",
                 "#8b5cf6", "#a78bfa", "#241e38", "#f5f3ff", "#31294c", "#524678", "#7c3aed", "#c4b5fd"),
      makePreset("burgundy", "newtab.theme_burgundy", "colorful",
                 "#e11d48", "#fb7185", "#29101a", "#fff1f2", "#3b1726", "#662842", "#6b122c", "#be123c"),
      makePreset("red", "newtab.theme_red", "colorful",
                 "#ef4444", "#f87171", "#2b1214", "#fef2f2", "#3d1a1d", "#6e2e33", "#991b1b", "#ef4444"),
      makePreset("orange", "newtab.theme_orange", "colorful",
                 "#f97316", "#fb923c", "#2c180c", "#fff7ed", "#3e2212", "#6e3e22", "#9a3412", "#f97316"),
      makePreset("gold", "newtab.theme_gold", "colorful",
                 "#eab308", "#facc15", "#271f0b", "#fefce8", "#382d12", "#635022", "#854d0e", "#eab308"),
      makePreset("yellow", "newtab.theme_yellow", "colorful",
                 "#f59e0b", "#fde047", "#29220e", "#fefce8", "#3b3216", "#665726", "#ca8a04", "#fde047"),
      makePreset("green", "newtab.theme_green", "colorful",
                 "#22c55e", "#4ade80", "#0f2418", "#f0fdf4", "#173323", "#2b5c40", "#166534", "#22c55e"),
      makePreset("emerald", "newtab.theme_emerald", "colorful",
                 "#10b981", "#34d399", "#0b241d", "#ecfdf5", "#13352c", "#225e4e", "#065f46", "#10b981"),
      makePreset("turquoise", "newtab.theme_turquoise", "colorful",
                 "#14b8a6", "#2dd4bf", "#0b2324", "#f0fdfa", "#133436", "#235c60", "#0f766e", "#2dd4bf"),
      makePreset("cyan", "newtab.theme_cyan", "colorful",
                 "#06b6d4", "#22d3ee", "#0a212a", "#ecfeff", "#12313e", "#22576e", "#0e7490", "#22d3ee"),
      makePreset("blue", "newtab.theme_blue", "colorful",
                 "#3b82f6", "#60a5fa", "#0f1d36", "#eff6ff", "#182b4d", "#2c4c82", "#1d4ed8", "#3b82f6"),
      makePreset("navy", "newtab.theme_navy", "colorful",
                 "#6366f1", "#818cf8", "#101730", "#eef2ff", "#192347", "#2e3e78", "#1e1b4b", "#4338ca"),
      makePreset("pink", "newtab.theme_pink", "colorful",
                 "#ec4899", "#f472b6", "#2b1222", "#fdf2f8", "#3d1a30", "#6e2e56", "#9d174d", "#ec4899"),

      // C. Gradient (8)
      makePreset("grad-purple-blue", "newtab.theme_grad_purple_blue", "gradient",
                 "#8b5cf6", "#3b82f6", "#171430", "#f5f3ff", "#221e46", "#443d82", "#7c3aed", "#2563eb"),
      makePreset("grad-red-orange", "newtab.theme_grad_red_orange", "gradient",
                 "#f97316", "#ef4444", "#2b1310", "#fff7ed", "#3d1c17", "#70342b", "#dc2626", "#f97316"),
      makePreset("grad-blue-turquoise", "newtab.theme_grad_blue_turquoise", "gradient",
                 "#14b8a6", "#3b82f6", "#0b1f2e", "#f0fdfa", "#132f42", "#245675", "#1d4ed8", "#14b8a6"),
      makePreset("grad-black-purple", "newtab.theme_grad_black_purple", "gradient",
                 "#a855f7", "#6d28d9", "#120c1c", "#f5f3ff", "#1c132b", "#3d295e", "#09090b", "#7e22ce"),
      makePreset("grad-green-black", "newtab.theme_grad_green_black", "gradient",
                 "#10b981", "#22c55e", "#0a1712", "#ecfdf5", "#11241c", "#214737", "#090d0b", "#15803d"),
      makePreset("grad-sunset", "newtab.theme_grad_sunset", "gradient",
                 "#f43f5e", "#f59e0b", "#2a1420", "#fff1f2", "#3b1c2d", "#6e3352", "#be185d", "#f59e0b"),
      makePreset("grad-aurora", "newtab.theme_grad_aurora", "gradient",
                 "#2dd4bf", "#34d399", "#0a2026", "#ecfdf5", "#123038", "#235a66", "#0f766e", "#4ade80"),
      makePreset("grad-night-sky", "newtab.theme_grad_night_sky", "gradient",
                 "#60a5fa", "#818cf8", "#0c1326", "#eff6ff", "#14203d", "#293d70", "#0f172a", "#4f46e5"),
  };
  return presets;
}

bool isBuiltinThemeId(const QString &id) {
  for (const auto &t : builtinThemes()) {
    if (t.id == id) return true;
  }
  return false;
}

QVector<ThemeDefinition> loadCustomThemes() {
  QVector<ThemeDefinition> result;
  QSettings s;
  const QByteArray raw = s.value(QString::fromLatin1(kCustomThemesKey)).toByteArray();
  if (raw.isEmpty()) return result;
  const QJsonArray arr = QJsonDocument::fromJson(raw).array();
  for (const QJsonValue &v : arr) {
    if (result.size() >= kMaxCustomThemes) break;
    const QJsonObject o = v.toObject();
    const QString id = o.value(QStringLiteral("id")).toString();
    const QString name = o.value(QStringLiteral("name")).toString().trimmed().left(48);
    if (!id.startsWith(QLatin1String("custom-")) || !isValidThemeId(id) || name.isEmpty()) continue;
    ThemeDefinition d;
    d.id = id;
    d.name = name;
    d.category = QStringLiteral("custom");
    d.accent = normalizeHex(o.value(QStringLiteral("accent")).toString(), QStringLiteral("#58a6c7"));
    d.accentSecondary = normalizeHex(o.value(QStringLiteral("accentSecondary")).toString(), d.accent);
    d.background = normalizeHex(o.value(QStringLiteral("background")).toString(), QStringLiteral("#18222d"));
    d.text = normalizeHex(o.value(QStringLiteral("text")).toString(), QStringLiteral("#edf4fb"));
    d.card = normalizeHex(o.value(QStringLiteral("card")).toString(), QStringLiteral("#223040"));
    d.border = normalizeHex(o.value(QStringLiteral("border")).toString(), QStringLiteral("#3b4d63"));
    d.gradientStart = normalizeHex(o.value(QStringLiteral("gradientStart")).toString(), d.accent);
    d.gradientEnd = normalizeHex(o.value(QStringLiteral("gradientEnd")).toString(), d.accentSecondary);
    d.builtin = false;
    result.append(d);
  }
  return result;
}

QVector<ThemeDefinition> allThemes() {
  QVector<ThemeDefinition> combined = builtinThemes();
  combined.append(loadCustomThemes());
  return combined;
}

ThemeDefinition themeById(const QString &id) {
  for (const auto &t : builtinThemes()) {
    if (t.id == id) return t;
  }
  for (const auto &t : loadCustomThemes()) {
    if (t.id == id) return t;
  }
  return builtinThemes().constFirst();
}

QString activeThemeId() {
  QSettings s;
  const QString stored = s.value(QString::fromLatin1(kActiveThemeKey), QStringLiteral("default")).toString().trimmed();
  if (stored.isEmpty()) return QStringLiteral("default");
  for (const auto &t : allThemes()) {
    if (t.id == stored) return stored;
  }
  return QStringLiteral("default");
}

bool setActiveThemeId(const QString &id) {
  if (!isValidThemeId(id)) return false;
  bool exists = false;
  for (const auto &t : allThemes()) {
    if (t.id == id) {
      exists = true;
      break;
    }
  }
  if (!exists) return false;
  QSettings s;
  s.setValue(QString::fromLatin1(kActiveThemeKey), id);
  s.sync();
  return true;
}

QString saveCustomTheme(const ThemeDefinition &input, QString *errorOut) {
  const QString cleanName = input.name.trimmed().left(48);
  if (cleanName.isEmpty()) {
    if (errorOut) *errorOut = QStringLiteral("name-empty");
    return {};
  }
  if (!input.id.isEmpty() && isBuiltinThemeId(input.id)) {
    if (errorOut) *errorOut = QStringLiteral("builtin-protected");
    return {};
  }
  ThemeDefinition sanitized;
  sanitized.name = cleanName;
  sanitized.category = QStringLiteral("custom");
  sanitized.accent = normalizeHex(input.accent, QStringLiteral("#58a6c7"));
  sanitized.accentSecondary = normalizeHex(input.accentSecondary, sanitized.accent);
  sanitized.background = normalizeHex(input.background, QStringLiteral("#18222d"));
  sanitized.card = normalizeHex(input.card, QStringLiteral("#223040"));
  sanitized.border = normalizeHex(input.border, QStringLiteral("#3b4d63"));
  sanitized.gradientStart = normalizeHex(input.gradientStart, sanitized.accent);
  sanitized.gradientEnd = normalizeHex(input.gradientEnd, sanitized.accentSecondary);
  // Enforce readable text contrast against both background and card.
  const QColor safeText = ensureTextContrast(QColor(normalizeHex(input.text, QStringLiteral("#edf4fb"))),
                                             QColor(sanitized.background), 4.5);
  sanitized.text = safeText.name(QColor::HexRgb);
  sanitized.builtin = false;

  QVector<ThemeDefinition> customs = loadCustomThemes();
  if (!input.id.isEmpty()) {
    if (!input.id.startsWith(QLatin1String("custom-")) || !isValidThemeId(input.id)) {
      if (errorOut) *errorOut = QStringLiteral("invalid-id");
      return {};
    }
    for (int i = 0; i < customs.size(); ++i) {
      if (customs[i].id == input.id) {
        sanitized.id = input.id;
        customs[i] = sanitized;
        persistCustomThemes(customs);
        return sanitized.id;
      }
    }
  }

  if (customs.size() >= kMaxCustomThemes) {
    if (errorOut) *errorOut = QStringLiteral("limit-reached");
    return {};
  }
  const QString rawUuid = QUuid::createUuid().toString(QUuid::Id128).left(12).toLower();
  sanitized.id = QStringLiteral("custom-") + rawUuid;
  customs.append(sanitized);
  persistCustomThemes(customs);
  return sanitized.id;
}

bool deleteCustomTheme(const QString &id) {
  if (id.isEmpty() || isBuiltinThemeId(id) || !id.startsWith(QLatin1String("custom-"))) {
    return false;
  }
  QVector<ThemeDefinition> customs = loadCustomThemes();
  const int before = customs.size();
  customs.erase(std::remove_if(customs.begin(), customs.end(),
                               [&id](const ThemeDefinition &t) { return t.id == id; }),
                customs.end());
  if (customs.size() == before) return false;
  persistCustomThemes(customs);
  if (activeThemeId() == id) {
    setActiveThemeId(QStringLiteral("default"));
  }
  return true;
}

double contrastRatio(const QColor &a, const QColor &b) {
  const double l1 = relativeLuminance(a);
  const double l2 = relativeLuminance(b);
  const double lighter = std::max(l1, l2);
  const double darker = std::min(l1, l2);
  return (lighter + 0.05) / (darker + 0.05);
}

QColor ensureTextContrast(const QColor &preferredText, const QColor &background, double minRatio) {
  if (preferredText.isValid() && contrastRatio(preferredText, background) >= minRatio) {
    return preferredText;
  }
  const QColor darkCandidate(0x14, 0x1c, 0x26);
  const QColor lightCandidate(0xf4, 0xf7, 0xfb);
  const double darkSoftRatio = contrastRatio(darkCandidate, background);
  const double lightSoftRatio = contrastRatio(lightCandidate, background);
  const QColor softBest = (darkSoftRatio >= lightSoftRatio) ? darkCandidate : lightCandidate;
  if (std::max(darkSoftRatio, lightSoftRatio) >= minRatio) {
    return softBest;
  }
  const QColor pureDark(0x00, 0x00, 0x00);
  const QColor pureLight(0xff, 0xff, 0xff);
  return contrastRatio(pureDark, background) >= contrastRatio(pureLight, background)
             ? pureDark
             : pureLight;
}

ResolvedThemePalette resolveTheme(const ThemeDefinition &def, bool isLight) {
  ResolvedThemePalette p;
  p.id = def.id;
  p.name = def.displayName();
  p.category = def.category;
  p.isLight = isLight;
  p.isDefault = (def.id == QLatin1String("default"));
  p.custom = !def.builtin;
  p.gradientStart = QColor(def.gradientStart);
  p.gradientEnd = QColor(def.gradientEnd);

  const QColor baseAccent(def.accent);
  const QColor baseAccent2(def.accentSecondary);

  if (p.isDefault) {
    if (isLight) {
      p.windowBg = QColor(QStringLiteral("#eef2f7"));
      p.toolbarBg = QColor(QStringLiteral("#ffffff"));
      p.omniboxBg = QColor(QStringLiteral("#f3f6fa"));
      p.omniboxFocusBg = QColor(QStringLiteral("#ffffff"));
      p.omniboxBorder = QColor(QStringLiteral("#c1ccd8"));
      p.text = QColor(QStringLiteral("#17212b"));
      p.mutedText = QColor(QStringLiteral("#526274"));
      p.accent = QColor(QStringLiteral("#1873d1"));
      p.accentSecondary = QColor(QStringLiteral("#3b82f6"));
      p.cardBg = QColor(QStringLiteral("#ffffff"));
      p.border = QColor(QStringLiteral("#d3dbe5"));
      p.activeTabBg = QColor(QStringLiteral("#ffffff"));
    } else {
      p.windowBg = QColor(QStringLiteral("#1c1b22"));
      p.toolbarBg = QColor(QStringLiteral("#2b2a33"));
      p.omniboxBg = QColor(QStringLiteral("#1c1b22"));
      p.omniboxFocusBg = QColor(QStringLiteral("#16151d"));
      p.omniboxBorder = QColor(QStringLiteral("#3c4043"));
      p.text = QColor(QStringLiteral("#f1f3f4"));
      p.mutedText = QColor(QStringLiteral("#9dafc1"));
      p.accent = QColor(QStringLiteral("#58a6c7"));
      p.accentSecondary = QColor(QStringLiteral("#8ab4f8"));
      p.cardBg = QColor(QStringLiteral("#1b2632"));
      p.border = QColor(QStringLiteral("#344353"));
      p.activeTabBg = QColor(QStringLiteral("#2b2a33"));
    }
    p.accentFg = ensureTextContrast(isLight ? Qt::white : QColor(0x0b, 0x16, 0x20), p.accent, 4.5);
    p.accentHover = isLight ? p.accent.lighter(110) : p.accent.lighter(112);
    p.accentFocus = isLight ? p.accent : p.accent.lighter(118);
    p.accentSoftBg = isLight ? QColor(QStringLiteral("#dceeff")) : QColor(QStringLiteral("#274459"));
    p.accentSoftBorder = isLight ? QColor(QStringLiteral("#b7d3f2")) : QColor(QStringLiteral("#3c6580"));
    p.accentSoftText = ensureTextContrast(isLight ? QColor(QStringLiteral("#0b4a84")) : QColor(QStringLiteral("#f4f9ff")),
                                          p.accentSoftBg, 4.5);
    return p;
  }

  // Adapt non-default built-in and custom themes cleanly to the active Light or
  // Dark appearance mode while honoring the theme's color character & contrast.
  const QColor userBg(def.background);
  const QColor userCard(def.card);
  const QColor userBorder(def.border);
  const QColor userText(def.text);

  if (isLight) {
    // Keep crisp light surfaces subtly tinted by the theme's accent/background.
    const QColor tintBase = (userBg.lightness() >= 195) ? userBg : blend(QColor(0xf4, 0xf6, 0xfa), baseAccent, 0.11);
    p.windowBg = tintBase;
    p.toolbarBg = (userCard.lightness() >= 225) ? userCard : blend(QColor(0xff, 0xff, 0xff), baseAccent, 0.045);
    p.omniboxBg = blend(p.windowBg, Qt::white, 0.50);
    p.omniboxFocusBg = Qt::white;
    p.omniboxBorder = blend(QColor(0xc2, 0xcc, 0xd8), baseAccent, 0.25);
    p.cardBg = blend(QColor(0xff, 0xff, 0xff), baseAccent, 0.035);
    p.border = blend(QColor(0xcf, 0xd9, 0xe4), baseAccent, 0.22);
    p.activeTabBg = p.toolbarBg;
    // Ensure accent has good contrast on light surfaces (darken overly bright yellows/cyans).
    p.accent = (contrastRatio(baseAccent, p.toolbarBg) >= 3.0) ? baseAccent : baseAccent.darker(145);
    p.accentSecondary = (contrastRatio(baseAccent2, p.toolbarBg) >= 3.0) ? baseAccent2 : baseAccent2.darker(135);
    p.text = ensureTextContrast(userText, p.toolbarBg, 4.5);
    p.mutedText = ensureTextContrast(blend(p.text, p.toolbarBg, 0.34), p.toolbarBg, 4.5);
    p.accentFg = ensureTextContrast(Qt::white, p.accent, 4.5);
    p.accentHover = p.accent.darker(112);
    p.accentFocus = p.accent;
    p.accentSoftBg = blend(Qt::white, p.accent, 0.14);
    p.accentSoftBorder = blend(p.border, p.accent, 0.50);
    p.accentSoftText = ensureTextContrast(p.accent.darker(135), p.accentSoftBg, 4.5);
  } else {
    // Deep rich dark surfaces tinted by the theme's character.
    const QColor darkBg = (userBg.lightness() <= 72) ? userBg : blend(QColor(0x16, 0x19, 0x22), baseAccent, 0.16);
    const QColor darkToolbar = (userCard.lightness() <= 92 && userCard.lightness() > darkBg.lightness())
                                   ? userCard
                                   : blend(darkBg, Qt::white, 0.085);
    p.windowBg = darkBg;
    p.toolbarBg = darkToolbar;
    p.omniboxBg = blend(darkBg, Qt::black, 0.16);
    p.omniboxFocusBg = blend(darkBg, Qt::black, 0.28);
    p.omniboxBorder = (userBorder.lightness() >= 45 && userBorder.lightness() <= 145)
                          ? userBorder
                          : blend(darkToolbar, baseAccent, 0.32);
    p.cardBg = darkToolbar;
    p.border = p.omniboxBorder;
    p.activeTabBg = darkToolbar;
    p.accent = (contrastRatio(baseAccent, p.toolbarBg) >= 3.0) ? baseAccent : baseAccent.lighter(135);
    p.accentSecondary = (contrastRatio(baseAccent2, p.toolbarBg) >= 3.0) ? baseAccent2 : baseAccent2.lighter(130);
    p.text = ensureTextContrast(userText, p.toolbarBg, 4.5);
    p.mutedText = ensureTextContrast(blend(p.text, p.toolbarBg, 0.32), p.toolbarBg, 4.5);
    p.accentFg = ensureTextContrast(QColor(0x0b, 0x16, 0x20), p.accent, 4.5);
    p.accentHover = p.accent.lighter(112);
    p.accentFocus = p.accent.lighter(118);
    p.accentSoftBg = blend(darkBg, p.accent, 0.24);
    p.accentSoftBorder = blend(darkToolbar, p.accent, 0.55);
    p.accentSoftText = ensureTextContrast(p.accent.lighter(135), p.accentSoftBg, 4.5);
  }
  return p;
}

ResolvedThemePalette resolveActiveTheme(bool isLight) {
  return resolveTheme(themeById(activeThemeId()), isLight);
}

namespace {

class DaliNiraIndicatorStyle final : public QProxyStyle {
 public:
  explicit DaliNiraIndicatorStyle(const QString &baseKey) : QProxyStyle(baseKey) {}

  int pixelMetric(PixelMetric metric, const QStyleOption *option = nullptr,
                  const QWidget *widget = nullptr) const override {
    switch (metric) {
      case PM_IndicatorWidth:
      case PM_IndicatorHeight:
      case PM_ExclusiveIndicatorWidth:
      case PM_ExclusiveIndicatorHeight:
        return 18;
      default:
        return QProxyStyle::pixelMetric(metric, option, widget);
    }
  }

  void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                     const QWidget *widget = nullptr) const override {
    if (!option || !painter) {
      QProxyStyle::drawPrimitive(element, option, painter, widget);
      return;
    }
    if (element != PE_IndicatorCheckBox && element != PE_IndicatorRadioButton) {
      QProxyStyle::drawPrimitive(element, option, painter, widget);
      return;
    }

    const bool isLight = dalinira::layout::applicationUsesLightTheme();
    QColor accent = QGuiApplication::palette().color(QPalette::Highlight);
    if (!accent.isValid()) {
      accent = isLight ? QColor(QStringLiteral("#1873d1")) : QColor(QStringLiteral("#58a6c7"));
    }

    const bool enabled = option->state.testFlag(State_Enabled);
    const bool hovered = enabled && option->state.testFlag(State_MouseOver);
    const bool focused = enabled && option->state.testFlag(State_HasFocus);
    const bool checked = option->state.testFlag(State_On);
    const bool indeterminate = option->state.testFlag(State_NoChange);

    QColor fill = isLight ? (hovered ? QColor(QStringLiteral("#f2f6fa")) : QColor(QStringLiteral("#ffffff")))
                          : (hovered ? QColor(QStringLiteral("#1b2532")) : QColor(QStringLiteral("#141c25")));
    QColor border = isLight ? (hovered ? QColor(QStringLiteral("#6f8296")) : QColor(QStringLiteral("#9aabbd")))
                            : (hovered ? QColor(QStringLiteral("#6b7f94")) : QColor(QStringLiteral("#4a5b6e")));
    QColor mark = accent;
    if (checked || indeterminate) {
      border = accent;
      border.setAlpha(focused ? 255 : (isLight ? 215 : 195));
    } else if (focused) {
      border = accent;
    }
    if (!enabled) {
      fill.setAlpha(140);
      border.setAlpha(110);
      mark.setAlpha(120);
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    const QRectF rectF(option->rect);
    const qreal side = std::min(rectF.width(), rectF.height());
    const QRectF box(rectF.center().x() - side / 2.0 + 1.0,
                     rectF.center().y() - side / 2.0 + 1.0,
                     std::max<qreal>(4.0, side - 2.0),
                     std::max<qreal>(4.0, side - 2.0));

    if (element == PE_IndicatorCheckBox) {
      painter->setBrush(fill);
      painter->setPen(QPen(border, focused ? 1.8 : 1.4));
      painter->drawRoundedRect(box, 4.0, 4.0);

      if (checked) {
        QPainterPath checkPath;
        checkPath.moveTo(box.left() + box.width() * 0.23, box.top() + box.height() * 0.52);
        checkPath.lineTo(box.left() + box.width() * 0.42, box.top() + box.height() * 0.72);
        checkPath.lineTo(box.left() + box.width() * 0.78, box.top() + box.height() * 0.29);
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(mark, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->drawPath(checkPath);
      } else if (indeterminate) {
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(mark, 2.2, Qt::SolidLine, Qt::RoundCap));
        const qreal cy = box.center().y();
        painter->drawLine(QPointF(box.left() + box.width() * 0.25, cy),
                          QPointF(box.left() + box.width() * 0.75, cy));
      }
    } else {
      painter->setBrush(fill);
      painter->setPen(QPen(border, focused ? 1.8 : 1.5));
      painter->drawEllipse(box);

      if (checked) {
        const qreal dotRadius = box.width() * 0.26;
        painter->setPen(Qt::NoPen);
        painter->setBrush(mark);
        painter->drawEllipse(box.center(), dotRadius, dotRadius);
      }
    }
    painter->restore();
  }
};

}  // namespace

void applyActiveThemeToApplicationPalette(QApplication *app) {
  if (!app) return;
  QPalette pal = app->palette();
  if (!app->property("dalinira-indicator-style-installed").toBool()) {
    app->setProperty("dalinira-indicator-style-installed", true);
    const QString baseKey = (app->style() && !app->style()->objectName().isEmpty())
                                ? app->style()->objectName()
                                : QStringLiteral("Fusion");
    app->setStyle(new DaliNiraIndicatorStyle(baseKey));
  }
  const bool isLight = pal.color(QPalette::Window).lightness() >= 128;
  const ResolvedThemePalette resolved = resolveActiveTheme(isLight);
  pal.setColor(QPalette::Highlight, resolved.accent);
  pal.setColor(QPalette::HighlightedText, resolved.accentFg);
  pal.setColor(QPalette::Link, resolved.accent);
  pal.setColor(QPalette::LinkVisited, resolved.accentSecondary);
  app->setPalette(pal);
}

QJsonObject buildNewTabThemesPayload(bool isLight) {
  const ResolvedThemePalette resolved = resolveActiveTheme(isLight);
  QJsonArray customArr;
  for (const auto &t : loadCustomThemes()) {
    customArr.append(t.toJson());
  }
  return QJsonObject{
      {QStringLiteral("active"), resolved.toNewTabJson()},
      {QStringLiteral("custom"), customArr},
  };
}

}  // namespace dalinira::theme
