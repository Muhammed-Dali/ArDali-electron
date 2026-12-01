// The Tor control popup must open from a programmatic click (no input serial) and close
// without a window-system grab: Qt::Popup is a grabbing xdg_popup on Wayland and was refused
// in the r3 live run ("Failed to create grabbing popup"). Headless (offscreen) check.
#include "tor/tor_browser_service.h"
#include "tor/tor_ui_widgets.h"

#include <cassert>
#include <iostream>

#include <QApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWidget>

using dalinira::tor::TorBrowserService;
using dalinira::tor::TorToolbarButton;

int main(int argc, char *argv[]) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QApplication app(argc, argv);
  TorBrowserService service;
  QWidget window;
  window.resize(800, 600);
  auto *button = new TorToolbarButton(&service, &window);
  button->setGeometry(700, 10, 60, 28);
  window.show();
  QApplication::processEvents();

  auto *popup = button->popup();
  assert(popup);
  const Qt::WindowFlags flags = popup->windowFlags();
  assert((flags & Qt::WindowType_Mask) == Qt::ToolTip);  // not Qt::Popup (grab), not Qt::Tool (managed)
  assert(flags & Qt::FramelessWindowHint);
  assert(!(flags & Qt::WindowTransparentForInput));       // must still take clicks
  assert(popup->testAttribute(Qt::WA_ShowWithoutActivating));
  assert(!popup->isVisible());

  // Programmatic open (what keyboard activation and the live verify flow do).
  button->click();
  QApplication::processEvents();
  assert(popup->isVisible());
  assert(!popup->enableToggle()->isChecked());  // Tor stays OFF by default

  // Toggle closes.
  button->click();
  QApplication::processEvents();
  assert(!popup->isVisible());

  // Escape closes.
  button->click();
  QApplication::processEvents();
  assert(popup->isVisible());
  QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(&window, &escape);
  QApplication::processEvents();
  assert(!popup->isVisible());

  // A press inside the popup keeps it open; a press outside closes it.
  button->click();
  QApplication::processEvents();
  assert(popup->isVisible());
  const QPointF inside = popup->frameGeometry().center();
  QMouseEvent pressInside(QEvent::MouseButtonPress, popup->mapFromGlobal(inside), inside, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(popup, &pressInside);
  QApplication::processEvents();
  assert(popup->isVisible());
  const QPointF outside = window.mapToGlobal(QPointF(20, 300));
  QMouseEvent pressOutside(QEvent::MouseButtonPress, QPointF(20, 300), outside, Qt::LeftButton, Qt::LeftButton,
                           Qt::NoModifier);
  QApplication::sendEvent(&window, &pressOutside);
  QApplication::processEvents();
  assert(!popup->isVisible());

  // Hiding the anchor (window close, toolbar relayout) closes it and drops the filter.
  button->click();
  QApplication::processEvents();
  assert(popup->isVisible());
  button->hide();
  QApplication::processEvents();
  assert(!popup->isVisible());

  std::cout << "tor control popup window: PASS\n";
  return 0;
}
