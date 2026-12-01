#include <QApplication>
#include <QIcon>
#include <QPalette>
#include <QWidget>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>

#include "tab_throbber.h"

void testStartAndFinishLoading() {
  QWidget view;  // any tab page object
  QObject owner;
  TabThrobber &throbber = TabThrobber::instance();

  assert(!throbber.isLoading(&view));
  throbber.startLoading(&view, &owner);

  assert(throbber.isLoading(&view));
  assert(throbber.isTimerActive());

  throbber.finishLoading(&view, true);
  assert(!throbber.isLoading(&view));
  assert(!throbber.isTimerActive());
  std::cout << "[PASS] testStartAndFinishLoading" << std::endl;
}

void testImmediateActivation() {
  QWidget view;  // any tab page object
  QObject owner;
  TabThrobber &throbber = TabThrobber::instance();

  throbber.startLoading(&view, &owner);

  assert(throbber.isLoading(&view));
  assert(throbber.isThrobberVisible(&view)); // Even fast reloads animate immediately

  throbber.finishLoading(&view, true);
  assert(!throbber.isThrobberVisible(&view));
  std::cout << "[PASS] testImmediateActivation" << std::endl;
}

void testCacheFaviconDuringLoad() {
  QWidget view;  // any tab page object
  QObject owner;
  TabThrobber &throbber = TabThrobber::instance();

  throbber.startLoading(&view, &owner);

  QPixmap px(16, 16);
  px.fill(Qt::red);
  const QIcon favicon(px);

  throbber.cacheFavicon(&view, favicon);
  assert(throbber.isLoading(&view));
  assert(!throbber.cachedFavicon(&view).isNull());

  throbber.finishLoading(&view, true);
  assert(!throbber.isLoading(&view));
  std::cout << "[PASS] testCacheFaviconDuringLoad" << std::endl;
}

void testOwnerUpdate() {
  QWidget view;  // any tab page object
  QObject owner1;
  QObject owner2;
  TabThrobber &throbber = TabThrobber::instance();

  throbber.startLoading(&view, &owner1);
  throbber.updateOwner(&view, &owner2);

  assert(throbber.isLoading(&view));
  throbber.finishLoading(&view, true);
  std::cout << "[PASS] testOwnerUpdate" << std::endl;
}

void testRenderThrobberIcon() {
  QPalette palette;
  const QIcon activeIcon = TabThrobber::renderThrobberIcon(5, palette, true, 1.0);
  const QIcon inactiveIcon = TabThrobber::renderThrobberIcon(5, palette, false, 2.0);

  assert(!activeIcon.isNull());
  assert(!inactiveIcon.isNull());
  assert(!activeIcon.pixmap(16, 16).isNull());
  assert(!inactiveIcon.pixmap(32, 32).isNull());

  std::cout << "[PASS] testRenderThrobberIcon" << std::endl;
}

int main(int argc, char *argv[]) {
  QApplication app(argc, argv);

  testStartAndFinishLoading();
  testImmediateActivation();
  testCacheFaviconDuringLoad();
  testOwnerUpdate();
  {
    QObject view, other, owner;
    auto &throbber = TabThrobber::instance();
    throbber.startLoading(&view, &owner);
    QPixmap px(16, 16); px.fill(Qt::yellow);
    throbber.cacheFavicon(&view, QIcon(px));
    throbber.startLoading(&view, &owner); // redirect/replacement without an idle gap
    assert(throbber.isThrobberVisible(&view));
    assert(throbber.cachedFavicon(&view).isNull());
    throbber.cacheFavicon(&view, QIcon(px));
    throbber.cacheFavicon(&view, QIcon()); // next document reports no icon
    assert(throbber.cachedFavicon(&view).isNull());
    throbber.startLoading(&other, &owner);
    throbber.finishLoading(&view, false);
    assert(!throbber.isThrobberVisible(&view));
    assert(throbber.isThrobberVisible(&other) && throbber.isTimerActive());
    throbber.removeView(&other);
    assert(!throbber.isTimerActive());
    auto *destroyed = new QObject;
    throbber.startLoading(destroyed, &owner);
    delete destroyed;
    assert(!throbber.isTimerActive());
    std::cout << "[PASS] replacement, no-icon, failure, multiple tabs and destruction" << std::endl;
  }
  testRenderThrobberIcon();

  std::cout << "All TabThrobber tests passed!" << std::endl;
  return 0;
}
