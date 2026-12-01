// Tab strip overflow scrolling: TabLayoutModel offset math (engine-free, no
// window). Offscreen QPA is only needed for QFontMetrics inside computeLayout.
#include <QApplication>
#include <QIcon>
#include <iostream>
#include "desktop_tabs/tab_appearance.h"
#include "desktop_tabs/tab_layout_model.h"

using namespace dalinira::desktop_tabs;

static int g_failures = 0;
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL line " << __LINE__ << ": " << #c << '\n'; ++g_failures; } } while (false)

static QVector<TabModelItem> makeItems(int pinned, int unpinned) {
  QVector<TabModelItem> items;
  for (int i = 0; i < pinned + unpinned; ++i) {
    TabModelItem item;
    item.tabId = uint64_t(i + 1);
    item.title = QStringLiteral("Tab %1").arg(i + 1);
    item.isPinned = i < pinned;
    items.append(item);
  }
  return items;
}

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  TabLayoutModel model(tabAppearance(TabStyle::ChromeCurved).layout);
  const auto &m = model.metrics();
  const int plusSlot = m.newTabButtonWidth + m.newTabButtonGap + 4;
  CHECK(plusSlot == 42);

  // Nothing overflows: no scrolling, reveal is a no-op.
  {
    const auto items = makeItems(0, 5);
    CHECK(model.computeContentWidth(1200, items) <= model.computeViewportWidth(1200, items));
    CHECK(model.computeMaxScrollOffset(1200, items) == 0);
    CHECK(model.clampScrollOffset(500, 1200, items) == 0);
    for (int a = 0; a < 5; ++a) CHECK(model.computeRevealOffset(1200, items, a, 0) == 0);
  }

  // 30 unpinned tabs in 1000px: tabs keep minTabWidth, the content scrolls.
  {
    const auto items = makeItems(0, 30);
    const int w = model.computeUnpinnedTabWidth(1000, 0, 30);
    CHECK(w == m.minTabWidth);
    CHECK(model.computeContentWidth(1000, items) == 30 * w);
    CHECK(model.computeViewportWidth(1000, items) == 1000 - plusSlot);
    const int max = model.computeMaxScrollOffset(1000, items);
    CHECK(max == 30 * w - (1000 - plusSlot));
    CHECK(model.clampScrollOffset(-5, 1000, items) == 0);
    CHECK(model.clampScrollOffset(100000, 1000, items) == max);
    CHECK(model.clampScrollOffset(123, 1000, items) == 123);

    // First / last / already visible / exactly at edges.
    CHECK(model.computeRevealOffset(1000, items, 0, 1000) == 0);
    CHECK(model.computeRevealOffset(1000, items, 29, 0) == max);
    CHECK(model.computeRevealOffset(1000, items, 3, 0) == 0);  // visible with its margin already
    const int viewport = 1000 - plusSlot;
    // The last tab that fits with its 16px margin stays put; one more scrolls minimally.
    int lastFit = -1;
    for (int i = 0; i < 30; ++i)
      if (model.computeRevealOffset(1000, items, i, 0) == 0) lastFit = i;
    CHECK(lastFit >= 0 && (lastFit + 1) * w + 16 <= viewport);
    CHECK(model.computeRevealOffset(1000, items, lastFit + 1, 0) == (lastFit + 2) * w + 16 - viewport);
    // Scrolled far right, the first tab is revealed at the left edge.
    CHECK(model.computeRevealOffset(1000, items, 0, max) == 0);

    // Property: every reveal puts the whole tab in the viewport, changes nothing when it
    // already fits with its margin, and never leaves the clamped range.
    for (int a = 0; a < 30; ++a) {
      for (int cur : {0, 1, 57, 400, 1000, max, max + 50}) {
        const int r = model.computeRevealOffset(1000, items, a, cur);
        CHECK(r >= 0 && r <= max);
        CHECK(a * w - r >= 0 && (a + 1) * w - r <= viewport);
        const int c = model.clampScrollOffset(cur, 1000, items);
        if (a * w - (a > 0 ? 16 : 0) >= c && (a + 1) * w + (a < 29 ? 16 : 0) - c <= viewport) CHECK(r == c);
      }
    }
  }

  // Pinned tabs: fixed, never scrolled; they shrink the viewport.
  {
    const auto items = makeItems(3, 20);
    CHECK(model.computePinnedWidth(items) == 3 * m.pinnedTabWidth);
    CHECK(model.computeViewportWidth(900, items) == 900 - 3 * m.pinnedTabWidth - plusSlot);
    CHECK(model.computeContentWidth(900, items) == 20 * m.minTabWidth);
    const int max = model.computeMaxScrollOffset(900, items);
    CHECK(max > 0);
    for (int pinned = 0; pinned < 3; ++pinned) CHECK(model.computeRevealOffset(900, items, pinned, 77) == 77);
    CHECK(model.computeRevealOffset(900, items, 22, 0) == max);
    CHECK(model.computeRevealOffset(900, items, 3, max) == 0);

    // computeLayout: pinned fixed, unpinned shifted by the offset.
    const auto still = model.computeLayout(900, items, 5, -1, -1, std::nullopt, QFont(), 0);
    const auto moved = model.computeLayout(900, items, 5, -1, -1, std::nullopt, QFont(), 250);
    for (int i = 0; i < items.size(); ++i) {
      const int shift = items[i].isPinned ? 0 : 250;
      CHECK(moved[i].logicalRect.x() == still[i].logicalRect.x() - shift);
      CHECK(moved[i].logicalRect.width() == still[i].logicalRect.width());
      CHECK(moved[i].visualRect.x() == still[i].visualRect.x() - shift);
    }
    CHECK(moved[0].logicalRect.x() == 0 && moved[1].logicalRect.x() == m.pinnedTabWidth);
    CHECK(still[3].logicalRect.x() == 3 * m.pinnedTabWidth);
  }

  // Insertion slots with a scroll offset equal the unscrolled answers for the
  // equivalent content position; the pinned region is not shifted.
  {
    const auto items = makeItems(2, 25);
    const int pinnedW = 2 * m.pinnedTabWidth;
    for (int offset : {0, 37, 250, 900}) {
      for (int x = 0; x < 900; x += 13) {
        const int content = x >= pinnedW ? x + offset : x;
        for (int dragged : {0, 1, 2, 10, 26}) {
          CHECK(model.computeInsertionSlot(900, items, dragged, QPoint(x, 10), offset) ==
                model.computeInsertionSlot(900, items, dragged, QPoint(content, 10), 0));
        }
        for (bool pinned : {false, true}) {
          CHECK(model.computeExternalInsertionIndex(900, items, pinned, QPoint(x, 10), offset) ==
                model.computeExternalInsertionIndex(900, items, pinned, QPoint(content, 10), 0));
        }
      }
    }
    // Dragging at a viewport x over a scrolled-off region reaches later slots.
    CHECK(model.computeInsertionSlot(900, items, 5, QPoint(300, 10), 900) >
          model.computeInsertionSlot(900, items, 5, QPoint(300, 10), 0));
  }

  // After a count change the offset is clamped again.
  {
    auto items = makeItems(0, 30);
    const int before = model.computeMaxScrollOffset(1000, items);
    items.resize(12);
    const int after = model.computeMaxScrollOffset(1000, items);
    CHECK(after < before);
    CHECK(model.clampScrollOffset(before, 1000, items) == after);
    items.resize(6);
    CHECK(model.computeMaxScrollOffset(1000, items) == 0);
    CHECK(model.computeRevealOffset(1000, items, 5, before) == 0);
  }

  // A viewport narrower than one tab, or an empty strip, never crashes or goes negative.
  {
    const auto items = makeItems(0, 3);
    for (int w : {0, 10, 60, 100}) {
      for (int a = -1; a <= 3; ++a) {
        const int r = model.computeRevealOffset(w, items, a, 0);
        CHECK(r >= 0 && r <= model.computeMaxScrollOffset(w, items));
      }
    }
    CHECK(model.computeContentWidth(500, {}) == 0);
    CHECK(model.computeRevealOffset(500, {}, 0, 0) == 0);
  }

  std::cout << (g_failures ? "FAILED" : "PASS") << " tab strip scroll model failures=" << g_failures << '\n';
  return g_failures ? 1 : 0;
}
