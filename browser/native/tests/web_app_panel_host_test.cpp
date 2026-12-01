// Web app window feature panel (webapp/web_app_panel_host.h): it covers the
// page area without hiding or switching the page, keeps a navigation stack
// (push / back / return to a page already open), closes on Esc and from the
// first page's back, follows the area's geometry and keeps pages alive.
// Offscreen, no web engine.
#include "webapp/web_app_panel_host.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include <cstdlib>
#include <iostream>

using dalinira::webapp::WebAppPanelHost;

namespace {
int failures = 0;

#define CHECK(condition)                                                \
  do {                                                                  \
    if (!(condition)) {                                                 \
      std::cerr << "FAIL " << __LINE__ << ": " #condition << std::endl; \
      ++failures;                                                       \
    }                                                                   \
  } while (false)

void wait(int ms) {
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 20);
}

void run() {
  QWidget host;
  host.resize(900, 600);
  auto *layout = new QVBoxLayout(&host);
  layout->setContentsMargins(0, 40, 0, 0);
  auto *pageStack = new QStackedWidget(&host);
  auto *page = new QWidget(pageStack);  // the app's page (the current tab)
  pageStack->addWidget(page);
  layout->addWidget(pageStack);
  host.show();
  wait(50);

  WebAppPanelHost panel(&host, pageStack);
  int overlayCalls = 0;
  panel.setOverlayHook([&overlayCalls](QWidget *widget) {
    ++overlayCalls;
    widget->raise();
  });
  int openedChanges = 0;
  bool lastOpen = false;
  QObject::connect(&panel, &WebAppPanelHost::openedChanged, [&](bool open) {
    ++openedChanges;
    lastOpen = open;
  });
  CHECK(!panel.isOpen());
  CHECK(!panel.isVisible());

  // Opening covers exactly the page area; the page stays shown and current.
  auto *downloads = new QWidget;
  panel.push(downloads, QStringLiteral("webapp.quick.downloads"));
  wait(20);
  CHECK(panel.isOpen());
  CHECK(panel.isVisible());
  CHECK(panel.depth() == 1);
  CHECK(panel.currentPage() == downloads);
  CHECK(openedChanges == 1 && lastOpen);
  CHECK(overlayCalls >= 1);
  CHECK(panel.geometry() == QRect(pageStack->mapTo(&host, QPoint(0, 0)), pageStack->size()));
  CHECK(page->isVisible());
  CHECK(pageStack->currentWidget() == page);

  // A sub-page, then back to the first page.
  auto *settings = new QWidget;
  panel.push(settings, QStringLiteral("webapp.quick.song_recognition"));
  CHECK(panel.depth() == 2);
  CHECK(panel.currentPage() == settings);
  CHECK(openedChanges == 1);  // still open: no new signal
  CHECK(panel.back());
  CHECK(panel.depth() == 1);
  CHECK(panel.currentPage() == downloads);
  CHECK(panel.isVisible());

  // Pushing a page already on the stack returns to it.
  panel.push(settings, QStringLiteral("webapp.quick.song_recognition"));
  auto *third = new QWidget;
  panel.push(third, QStringLiteral("webapp.quick.sound_effects"));
  CHECK(panel.depth() == 3);
  panel.push(downloads, QStringLiteral("webapp.quick.downloads"));
  CHECK(panel.depth() == 1);
  CHECK(panel.currentPage() == downloads);

  // The panel's back arrow from the first page closes it; the page shows.
  auto *backButton = panel.findChild<QToolButton *>(QStringLiteral("webAppPanelBack"));
  CHECK(backButton != nullptr);
  if (backButton) backButton->click();
  CHECK(!panel.isOpen());
  CHECK(!panel.isVisible());
  CHECK(openedChanges == 2 && !lastOpen);
  CHECK(page->isVisible());
  CHECK(!panel.back());  // nothing more to go back to

  // Pages stay alive (their state is kept) between openings.
  CHECK(panel.contains(downloads));
  CHECK(panel.contains(settings));

  // Esc closes the whole panel.
  panel.push(downloads, QStringLiteral("webapp.quick.downloads"));
  panel.push(settings, QStringLiteral("webapp.quick.song_recognition"));
  QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(&panel, &escape);
  CHECK(!panel.isOpen());
  CHECK(!panel.isVisible());

  // Follows the page area when the window resizes.
  panel.push(downloads, QStringLiteral("webapp.quick.downloads"));
  host.resize(700, 480);
  wait(50);
  CHECK(panel.geometry() == QRect(pageStack->mapTo(&host, QPoint(0, 0)), pageStack->size()));

  // A page deleted while on the stack drops out.
  panel.push(third, QStringLiteral("webapp.quick.sound_effects"));
  delete third;
  CHECK(panel.back());
  CHECK(panel.currentPage() == downloads);
  panel.closePanel();
  CHECK(!panel.isOpen());
}
}  // namespace

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  run();
  if (failures) {
    std::cerr << failures << " check(s) failed" << std::endl;
    return EXIT_FAILURE;
  }
  std::cout << "web app panel host: all checks passed" << std::endl;
  return EXIT_SUCCESS;
}
