#ifndef DALINIRA_DESKTOP_TABS_TAB_APPEARANCE_H_
#define DALINIRA_DESKTOP_TABS_TAB_APPEARANCE_H_

#include <QColor>
#include <QPainterPath>
#include <QRectF>
#include <QString>

#include "tab_drag_types.h"

namespace dalinira::desktop_tabs {

// Visual and layout values are kept together so painting, hit testing, and
// dragging all derive from the same logical tab geometry. Values are Qt
// logical pixels (DIPs); Qt performs the device-pixel conversion.
struct TabAppearance {
  LayoutMetrics layout;
  int surfaceTopInset = 2;
  int surfaceSideInset = 3;
  int surfaceBottomInset = 0;
  int separatorTopInset = 10;
  int separatorBottomInset = 9;
  qreal topCornerRadius = 10.0;
  qreal bottomCornerRadius = 10.0;
  qreal hoverCornerRadius = 8.0;
  int hoverDurationMs = 180;
  qreal hoverMaximumOpacity = 1.0;
  QColor activeFill;
  QColor hoverFill;
  QColor outline;
  QColor separator;
  QColor activeText;
  QColor inactiveText;
  QColor hoverText;
  bool connectsToToolbar = true;
};

TabStyle tabStyleFromPreference(const QString &value);
QString tabStylePreferenceValue(TabStyle style);
// The style's appearance for the current theme (light colors under the light
// application palette; geometry is the same in both).
const TabAppearance &tabAppearance(TabStyle style);
// The application palette is light (DaliNira's light theme, or a light system
// theme): tab and strip colors follow it. Widget palettes are not used: a
// style sheet pins those.
bool tabsUseLightTheme();

// Optional theme palette override applied by BrowserWindow when a non-default
// DaliNira theme preset or custom theme is active.
void setThemeTabColors(const QColor &activeFill,
                       const QColor &outline,
                       const QColor &hoverFill,
                       const QColor &activeText,
                       const QColor &inactiveText);
void clearThemeTabColors();

// Returns the actual painted surface inside a tab's logical/drag rect.
QRectF tabSurfaceRect(const QRectF &logicalRect, TabStyle style,
                      bool activeOrDragged);

// Standard active tabs use toolbar-connected lower shoulders; pill tabs
// remain a true rounded rectangle on all four sides.
QPainterPath tabSurfacePath(const QRectF &logicalRect, int stripHeight,
                            TabStyle style, bool activeOrDragged);

} // namespace dalinira::desktop_tabs

#endif // DALINIRA_DESKTOP_TABS_TAB_APPEARANCE_H_
