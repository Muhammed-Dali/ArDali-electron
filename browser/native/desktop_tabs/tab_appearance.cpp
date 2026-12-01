#include "tab_appearance.h"

#include <algorithm>

#include <QCoreApplication>
#include <QGuiApplication>
#include <QPalette>

// The toolbar-connected shoulder geometry and adjacency-aware separator
// behavior are a Qt adaptation of Chromium HorizontalTabStyleViews concepts.
// Chromium source: Copyright The Chromium Authors, BSD-style license. The
// original attribution headers remain intact in browser/native/tabs-complete.

namespace dalinira::desktop_tabs {
namespace {

LayoutMetrics chromeLayout() {
  LayoutMetrics metrics;
  metrics.minTabWidth = 116;
  metrics.preferredTabWidth = 240;
  metrics.pinnedTabWidth = 44;
  metrics.tabHeight = 40;
  metrics.closeButtonSize = 20;
  metrics.faviconSize = 18;
  metrics.activeContentLeftPadding = 16;
  metrics.inactiveContentLeftPadding = 14;
  metrics.faviconTitleSpacing = 8;
  metrics.closeButtonTrailingPadding = 8;
  metrics.closeButtonHitMargin = 3;
  metrics.newTabButtonWidth = 32;
  metrics.newTabButtonGap = 6;
  return metrics;
}

TabAppearance chromeAppearance() {
  TabAppearance result;
  result.layout = chromeLayout();
  result.surfaceTopInset = 2;
  result.surfaceSideInset = 3;
  result.surfaceBottomInset = 0;
  result.separatorTopInset = 11;
  result.separatorBottomInset = 10;
  result.topCornerRadius = 10.0;
  result.bottomCornerRadius = 10.0;
  result.hoverCornerRadius = 9.0;
  result.hoverDurationMs = 180;
  result.hoverMaximumOpacity = 1.0;
  result.activeFill = QColor(QStringLiteral("#2b2a33"));
  result.hoverFill = QColor(255, 255, 255, 25);
  result.outline = QColor(255, 255, 255, 18);
  result.separator = QColor(154, 160, 166, 105);
  result.activeText = QColor(QStringLiteral("#f1f3f4"));
  result.inactiveText = QColor(QStringLiteral("#c7cbd1"));
  result.hoverText = QColor(QStringLiteral("#f0f2f4"));
  return result;
}

TabAppearance floatingPillAppearance() {
  TabAppearance result = chromeAppearance();
  result.layout.minTabWidth = 112;
  result.layout.preferredTabWidth = 224;
  result.surfaceTopInset = 4;
  result.surfaceSideInset = 4;
  result.surfaceBottomInset = 4;
  result.separatorTopInset = 12;
  result.separatorBottomInset = 11;
  result.topCornerRadius = 10.0;
  result.bottomCornerRadius = 10.0;
  result.hoverCornerRadius = 10.0;
  result.hoverMaximumOpacity = 1.0;
  result.activeFill = QColor(QStringLiteral("#393842"));
  result.hoverFill = QColor(255, 255, 255, 28);
  result.outline = QColor(138, 180, 248, 78);
  result.separator = QColor(154, 160, 166, 78);
  result.connectsToToolbar = false;
  return result;
}

} // namespace

TabStyle tabStyleFromPreference(const QString &value) {
  const QString normalized = value.trimmed().toLower();
  if (normalized == QLatin1String("floating_pill") ||
      normalized == QLatin1String("modern_pill")) {
    return TabStyle::FloatingPill;
  }
  // Standard ("chrome_curved") is the default tab style.
  // Legacy removed styles ("dalinira_signature", "dalinira_connected",
  // "connected", "dalinira_baglantili") and empty/invalid values safely
  // migrate to Standard.
  return TabStyle::ChromeCurved;
}

QString tabStylePreferenceValue(TabStyle style) {
  switch (style) {
  case TabStyle::FloatingPill:
    return QStringLiteral("floating_pill");
  case TabStyle::ChromeCurved:
    return QStringLiteral("chrome_curved");
  }
  return QStringLiteral("chrome_curved");
}

// Light theme: the active tab is the white toolbar's surface on the light
// strip; text and lines are dark.
TabAppearance lightVariant(TabAppearance result, const QColor &outline, const QColor &separator, const QColor &hover) {
  result.activeFill = QColor(QStringLiteral("#ffffff"));
  result.hoverFill = hover;
  result.outline = outline;
  result.separator = separator;
  result.activeText = QColor(QStringLiteral("#17212b"));
  result.inactiveText = QColor(QStringLiteral("#4b5866"));
  result.hoverText = QColor(QStringLiteral("#17212b"));
  return result;
}

bool tabsUseLightTheme() {
  return qobject_cast<QGuiApplication *>(QCoreApplication::instance()) &&
         QGuiApplication::palette().color(QPalette::Window).lightness() >= 128;
}

struct CustomTabColorOverride {
  bool enabled = false;
  QColor activeFill;
  QColor outline;
  QColor hoverFill;
  QColor activeText;
  QColor inactiveText;
};

CustomTabColorOverride &customTabColorOverride() {
  static CustomTabColorOverride state;
  return state;
}

void setThemeTabColors(const QColor &activeFill,
                       const QColor &outline,
                       const QColor &hoverFill,
                       const QColor &activeText,
                       const QColor &inactiveText) {
  auto &state = customTabColorOverride();
  state.enabled = true;
  state.activeFill = activeFill;
  state.outline = outline;
  state.hoverFill = hoverFill;
  state.activeText = activeText;
  state.inactiveText = inactiveText;
}

void clearThemeTabColors() {
  customTabColorOverride().enabled = false;
}

const TabAppearance &tabAppearance(TabStyle style) {
  static const TabAppearance chrome = chromeAppearance();
  static const TabAppearance floatingPill = floatingPillAppearance();
  static const TabAppearance lightChrome = lightVariant(chrome, QColor(0, 0, 0, 22), QColor(60, 72, 86, 70), QColor(20, 40, 60, 16));
  static const TabAppearance lightFloatingPill = lightVariant(floatingPill, QColor(24, 115, 209, 70), QColor(60, 72, 86, 60), QColor(20, 40, 60, 16));
  const TabAppearance *base = &chrome;
  if (tabsUseLightTheme()) {
    switch (style) {
    case TabStyle::FloatingPill: base = &lightFloatingPill; break;
    case TabStyle::ChromeCurved: base = &lightChrome; break;
    }
  } else {
    switch (style) {
    case TabStyle::FloatingPill: base = &floatingPill; break;
    case TabStyle::ChromeCurved: base = &chrome; break;
    }
  }
  const auto &ov = customTabColorOverride();
  if (!ov.enabled) return *base;
  static TabAppearance themed;
  themed = *base;
  themed.activeFill = ov.activeFill;
  themed.outline = ov.outline;
  themed.hoverFill = ov.hoverFill;
  themed.activeText = ov.activeText;
  themed.inactiveText = ov.inactiveText;
  themed.hoverText = ov.activeText;
  return themed;
}

QRectF tabSurfaceRect(const QRectF &logicalRect, TabStyle style,
                      bool activeOrDragged) {
  const TabAppearance &appearance = tabAppearance(style);
  if (activeOrDragged && appearance.connectsToToolbar) {
    return logicalRect.adjusted(0.0, appearance.surfaceTopInset, 0.0, 1.0);
  }
  return logicalRect.adjusted(
      appearance.surfaceSideInset, appearance.surfaceTopInset,
      -appearance.surfaceSideInset, -appearance.surfaceBottomInset);
}

QPainterPath tabSurfacePath(const QRectF &logicalRect, int stripHeight,
                            TabStyle style, bool activeOrDragged) {
  const TabAppearance &appearance = tabAppearance(style);
  const QRectF surface = tabSurfaceRect(logicalRect, style, activeOrDragged);
  QPainterPath path;

  if (!activeOrDragged || !appearance.connectsToToolbar) {
    path.addRoundedRect(surface, appearance.hoverCornerRadius,
                        appearance.hoverCornerRadius);
    return path;
  }

  // Adapted from Chromium's horizontal tab geometry: the active surface ends
  // in lower shoulders and continues through the strip's lower clip edge so it
  // reads as one surface with the toolbar below.
  const qreal top = surface.top();
  const qreal bottom = std::max(surface.bottom(), qreal(stripHeight + 1));
  const qreal left = surface.left();
  const qreal right = surface.right() + 1.0;
  const qreal topRadius = std::min<qreal>(
      appearance.topCornerRadius, std::max<qreal>(0.0, surface.width() / 6.0));
  const qreal shoulder = appearance.bottomCornerRadius;

  path.moveTo(left - shoulder, bottom);
  path.cubicTo(left - shoulder * 0.52, bottom, left, bottom - shoulder * 0.45,
               left, bottom - shoulder);
  path.lineTo(left, top + topRadius);
  path.cubicTo(left, top + topRadius * 0.42, left + topRadius * 0.42, top,
               left + topRadius, top);
  path.lineTo(right - topRadius, top);
  path.cubicTo(right - topRadius * 0.42, top, right, top + topRadius * 0.42,
               right, top + topRadius);
  path.lineTo(right, bottom - shoulder);
  path.cubicTo(right, bottom - shoulder * 0.45, right + shoulder * 0.52, bottom,
               right + shoulder, bottom);
  path.closeSubpath();
  return path;
}

} // namespace dalinira::desktop_tabs
