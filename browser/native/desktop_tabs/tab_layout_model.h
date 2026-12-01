#ifndef DALINIRA_DESKTOP_TABS_TAB_LAYOUT_MODEL_H_
#define DALINIRA_DESKTOP_TABS_TAB_LAYOUT_MODEL_H_

#include <QFont>
#include <QFontMetrics>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QVariant>
#include <QVector>
#include <optional>

#include "tab_drag_types.h"

namespace dalinira::desktop_tabs {

struct TabModelItem {
  uint64_t tabId = 0;
  QString title;
  QIcon icon;
  bool isPinned = false;
  bool isAudible = false;
  bool isLoading = false;
  bool isSleeping = false;
  QVariant userData;
  bool isTor = false;
};

class TabLayoutModel {
 public:
  explicit TabLayoutModel(LayoutMetrics metrics = {});

  const LayoutMetrics &metrics() const { return metrics_; }
  void setMetrics(const LayoutMetrics &metrics);

  // Calculates the ideal (logical) bounds for every tab given the total strip width,
  // active items, dragged tab index and insertion slot.
  QVector<TabGeometry> computeLayout(
      int availableWidth,
      const QVector<TabModelItem> &items,
      int activeIndex,
      int draggedIndex = -1,
      int insertionSlot = -1,
      std::optional<QPoint> draggedTabTopLeft = std::nullopt,
      const QFont &font = QFont(),
      int scrollOffset = 0) const;

  // ---- Horizontal scrolling of the unpinned tab region ----------------
  // Pinned tabs stay fixed at the left. The unpinned tabs form a content
  // strip of computeContentWidth() pixels seen through a viewport of
  // computeViewportWidth() pixels that starts right after the pinned tabs and
  // ends before the "+" slot. scrollOffset is how many content pixels are
  // scrolled off to the left (0 = first unpinned tab at the viewport's left).
  // Tab widths never change: a scroll offset only shifts unpinned slots.
  int computePinnedWidth(const QVector<TabModelItem> &items) const;
  int computeViewportWidth(int availableWidth, const QVector<TabModelItem> &items) const;
  int computeContentWidth(int availableWidth, const QVector<TabModelItem> &items) const;
  int computeMaxScrollOffset(int availableWidth, const QVector<TabModelItem> &items) const;
  int clampScrollOffset(int offset, int availableWidth, const QVector<TabModelItem> &items) const;
  // The smallest scroll change that shows the whole active tab plus `margin`
  // px of the neighbouring content on each side (where there is any). Returns
  // the (clamped) current offset when the tab already fits, or is pinned.
  int computeRevealOffset(int availableWidth, const QVector<TabModelItem> &items,
                          int activeIndex, int currentOffset, int margin = 16) const;

  // Calculates unconstrained content width (sum of preferred tab widths)
  int computePreferredTotalWidth(const QVector<TabModelItem> &items) const;

  // Calculates ideal tab width for unpinned tabs
  int computeUnpinnedTabWidth(int availableWidth, int pinnedCount, int unpinnedCount) const;

  // Hit-test to find tab index at point
  int hitTestTabIndex(const QVector<TabGeometry> &geometries, const QPoint &point) const;

  // Hit-test close button of a tab
  bool hitTestCloseButton(const TabGeometry &geometry, const QPoint &point) const;

  // Calculates the insertion slot index (0..count-1) for a dragged tab at local coordinate
  int computeInsertionSlot(
      int availableWidth,
      const QVector<TabModelItem> &items,
      int draggedIndex,
      const QPoint &draggedLocalPoint,
      int scrollOffset = 0) const;

  // Calculates an insertion index (0..count) for a tab arriving from another
  // strip. Unlike computeInsertionSlot(), this can return the append position.
  int computeExternalInsertionIndex(
      int availableWidth,
      const QVector<TabModelItem> &items,
      bool draggedTabPinned,
      const QPoint &draggedLocalPoint,
      int scrollOffset = 0) const;

  // Recomputes icon/text/close hit bounds after animation changes visualRect.
  void applyVisualRect(TabGeometry &geometry, const QRect &visualRect,
                       const QFont &font = QFont()) const;

  // Returns the expanded strip bounding rect for detach threshold testing
  QRect computeDetachBoundary(const QSize &stripSize) const;

  // Returns the deliberately narrow strip-entry area used while a detached
  // tab is looking for a new owner. This must not reuse the wider detach
  // boundary or the tab can attach before it has actually reached the strip.
  QRect computeAttachBoundary(const QSize &stripSize) const;

  // Returns true if the pointer has broken through the magnetic detach boundary
  bool isOutsideDetachBoundary(const QPoint &localPoint, const QSize &stripSize) const;

  // Returns the bounding rect for the New Tab (+) button placed after the tabs
  QRect computeNewTabButtonRect(int visualTabsRight, const QSize &stripSize) const;

 private:
  LayoutMetrics metrics_;

  void computeSubRects(TabGeometry &geom, const QFontMetrics &fm) const;
};

}  // namespace dalinira::desktop_tabs

#endif  // DALINIRA_DESKTOP_TABS_TAB_LAYOUT_MODEL_H_
