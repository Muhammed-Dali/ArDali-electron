#pragma once

namespace dalinira::ui {

// Browser chrome metrics in Qt logical pixels. Qt 6 maps these to physical
// pixels using the screen's devicePixelRatio; callers must not multiply them.
struct BrowserChromeMetrics {
  // Spacing scale and corner radii shared by the tab strip, toolbar, omnibox,
  // icon buttons and caption buttons.
  static constexpr int spacingSmall = 4;
  static constexpr int spacingMedium = 8;
  static constexpr int spacingLarge = 12;
  static constexpr int radiusSmall = 6;
  static constexpr int radiusMedium = 10;
  // The address field's corner radius: half its height, a capsule in every
  // state (focused, suggestions open), as in Brave.
  static constexpr int radiusPill = 15;
  static constexpr int hoverRadius = 8;

  // The tab strip row, which also carries the caption buttons and is the
  // window's title-drag area.
  static constexpr int topBarHeight = 40;
  static constexpr int navigationBarHeight = 44;
  static constexpr int navigationButtonSize = 32;
  static constexpr int navigationIconSize = 20;
  static constexpr int omniboxHeight = 30;  // Brave's compact address field
  static_assert(radiusPill * 2 == omniboxHeight, "the address field is a capsule");
  static constexpr int bookmarkBarHeight = 34;
  static constexpr int bookmarkIconSize = 16;
  static constexpr int bookmarkButtonHeight = 26;
  static constexpr int tabSearchButtonSize = 32;

  // Caption buttons: the click cell spans the whole strip height and reaches
  // the window corner; the hover/pressed shape is a centred rounded square.
  static constexpr int captionCellWidth = 44;
  static constexpr int captionCellWidthCompact = 38;  // side-panel header
  static constexpr int captionShapeSize = 28;

  // Side-panel (vertical tabs) mode.
  static constexpr int sidePanelHeaderHeight = 28;
  static constexpr int sidePanelButtonSize = 30;
  static constexpr int sidePanelIconSize = 18;
  static constexpr int sidePanelAddressHeight = 32;
  static constexpr int sidePanelAddressRadius = sidePanelAddressHeight / 2;

  // Height of the load-progress line drawn on the bottom edge of the chrome.
  static constexpr int progressLineHeight = 2;
};

} // namespace dalinira::ui
