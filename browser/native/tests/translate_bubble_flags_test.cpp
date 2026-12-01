// The translate bubble must be a window-manager-unmanaged overlay: a Qt::Tool
// toplevel made KWin flag it as demanding attention (Plasma panel reveal).
#include "translate/translate_bubble_popup.h"

#include <cassert>
#include <iostream>

#include <QApplication>

int main(int argc, char *argv[]) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QApplication app(argc, argv);
  TranslateBubblePopup bubble;
  const Qt::WindowFlags flags = bubble.windowFlags();
  assert((flags & Qt::ToolTip) == Qt::ToolTip);
  assert((flags & Qt::Tool) != Qt::Tool);
  assert(flags & Qt::FramelessWindowHint);
  assert(flags & Qt::NoDropShadowWindowHint);
  assert(!(flags & Qt::WindowTransparentForInput));
  assert(bubble.testAttribute(Qt::WA_ShowWithoutActivating));
  assert(bubble.focusPolicy() == Qt::NoFocus);
  std::cout << "translate bubble flags: PASS\n";
  return 0;
}
