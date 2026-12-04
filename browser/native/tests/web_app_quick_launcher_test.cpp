// Web app quick-access button (webapp/web_app_quick_launcher.h): edge
// proximity, fan expansion, item clicks, drag along the edge, fullscreen
// suspension; and its preferences (items, order, live change signal).
// Offscreen, no web engine.
#include "webapp/web_app_quick_launcher.h"
#include "webapp/web_app_quick_launcher_settings.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPixmap>
#include <QSettings>
#include <QVBoxLayout>

#include <cstdlib>
#include <iostream>

using dalinira::webapp::WebAppQuickLauncher;
using dalinira::webapp::WebAppQuickLauncherSettings;

namespace {
int failures = 0;

#define CHECK(condition)                                                              \
  do {                                                                                \
    if (!(condition)) {                                                               \
      std::cerr << "FAIL " << __LINE__ << ": " #condition << std::endl;               \
      ++failures;                                                                     \
    }                                                                                 \
  } while (false)

void wait(int ms) {
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 20);
}

void click(QWidget *widget) {
  const QPointF local(widget->width() / 2.0, widget->height() / 2.0);
  const QPointF global = widget->mapToGlobal(local);
  QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(widget, &press);
  QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(widget, &release);
}

void testLauncher() {
  QWidget host;
  host.resize(900, 600);
  auto *layout = new QVBoxLayout(&host);
  layout->setContentsMargins(0, 40, 0, 0);  // a title bar above the page
  auto *page = new QWidget(&host);
  layout->addWidget(page);
  host.show();
  wait(50);

  WebAppQuickLauncher launcher(&host, page);
  launcher.setItems({{QStringLiteral("downloads"), {}, QStringLiteral("Downloads")},
                     {QStringLiteral("song_recognition"), {}, QStringLiteral("Song")},
                     {QStringLiteral("sound_effects"), {}, QStringLiteral("Sound")}});
  wait(20);

  // Idle: a thin handle on the page's right edge, items hidden.
  CHECK(launcher.state() == WebAppQuickLauncher::State::Idle);
  CHECK(launcher.orb()->isVisible());
  CHECK(launcher.orb()->width() == WebAppQuickLauncher::kHandleWidth);
  const QRect pageRect(page->mapTo(&host, QPoint(0, 0)), page->size());
  CHECK(launcher.orb()->geometry().right() <= pageRect.right());
  CHECK(launcher.orb()->geometry().top() >= pageRect.top());
  CHECK(!launcher.itemButton(QStringLiteral("downloads"))->isVisible());

  // Far from the edge: stays idle. Near the edge: grows into the round button.
  launcher.updatePointer(host.mapToGlobal(QPoint(200, 300)));
  CHECK(launcher.state() == WebAppQuickLauncher::State::Idle);
  CHECK(!launcher.pointerNearEdge(host.mapToGlobal(QPoint(200, 300))));
  launcher.updatePointer(host.mapToGlobal(QPoint(pageRect.right() - 20, 300)));
  CHECK(launcher.state() == WebAppQuickLauncher::State::Near);
  wait(250);
  CHECK(launcher.orb()->size() == QSize(WebAppQuickLauncher::kOrbSize, WebAppQuickLauncher::kOrbSize));
  // Above the page (the title bar) is not the page's edge.
  CHECK(!launcher.pointerNearEdge(host.mapToGlobal(QPoint(pageRect.right() - 5, 10))));

  // Leaving the edge hides it again after the delay.
  launcher.updatePointer(host.mapToGlobal(QPoint(100, 300)));
  CHECK(launcher.state() == WebAppQuickLauncher::State::Near);
  // The hide timer checks the real cursor, which offscreen stays outside.
  wait(WebAppQuickLauncher::kNearHideDelayMs + 250);
  CHECK(launcher.state() == WebAppQuickLauncher::State::Idle);

  // A click fans the items out on the page side, inside the page.
  launcher.updatePointer(host.mapToGlobal(QPoint(pageRect.right() - 10, 300)));
  wait(250);
  int stateChanges = 0;
  auto stateConnection = QObject::connect(&launcher, &WebAppQuickLauncher::stateChanged,
                                          [&stateChanges](WebAppQuickLauncher::State) { ++stateChanges; });
  click(launcher.orb());
  CHECK(launcher.state() == WebAppQuickLauncher::State::Expanded);
  CHECK(stateChanges == 1);
  QObject::disconnect(stateConnection);
  wait(250);
  const QRect orbRect = launcher.orb()->geometry();
  int previousY = -1;
  for (const QString &id : {QStringLiteral("downloads"), QStringLiteral("song_recognition"),
                            QStringLiteral("sound_effects")}) {
    QWidget *item = launcher.itemButton(id);
    CHECK(item && item->isVisible());
    CHECK(item->size() == QSize(WebAppQuickLauncher::kItemSize, WebAppQuickLauncher::kItemSize));
    CHECK(item->geometry().center().x() < orbRect.center().x());
    CHECK(pageRect.contains(item->geometry()));
    CHECK(item->geometry().center().y() > previousY);  // top to bottom in item order
    previousY = item->geometry().center().y();
  }
  // Items never overlap.
  CHECK(!launcher.itemButton(QStringLiteral("downloads"))->geometry().intersects(
      launcher.itemButton(QStringLiteral("song_recognition"))->geometry()));

  // An item click reports its id with itself as anchor and closes the fan.
  QStringList triggered;
  QWidget *triggeredAnchor = nullptr;
  QObject::connect(&launcher, &WebAppQuickLauncher::itemTriggered,
                   [&triggered, &triggeredAnchor](const QString &id, QWidget *anchor) {
    triggered << id;
    triggeredAnchor = anchor;
  });
  click(launcher.itemButton(QStringLiteral("sound_effects")));
  CHECK(triggered == QStringList({QStringLiteral("sound_effects")}));
  CHECK(triggeredAnchor == launcher.itemButton(QStringLiteral("sound_effects")));
  CHECK(launcher.state() != WebAppQuickLauncher::State::Expanded);
  wait(250);
  CHECK(!launcher.itemButton(QStringLiteral("sound_effects"))->isVisible());

  // A press elsewhere in the window closes an open fan.
  launcher.expand();
  CHECK(launcher.state() == WebAppQuickLauncher::State::Expanded);
  {
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(100, 300), host.mapToGlobal(QPointF(100, 300)),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(page, &press);
  }
  CHECK(launcher.state() != WebAppQuickLauncher::State::Expanded);

  // Vertical position: 0 = top, 1 = bottom, clamped, kept inside the page.
  launcher.setVerticalFraction(0.0);
  CHECK(launcher.orb()->geometry().top() >= pageRect.top());
  launcher.setVerticalFraction(5.0);
  CHECK(launcher.verticalFraction() == 1.0);
  CHECK(launcher.orb()->geometry().bottom() <= pageRect.bottom());

  // Dragging the orb moves it along the edge (no fan) and reports the place.
  launcher.setVerticalFraction(0.5);
  launcher.updatePointer(host.mapToGlobal(QPoint(pageRect.right() - 10, launcher.orb()->geometry().center().y())));
  wait(250);
  int moves = 0;
  QObject::connect(&launcher, &WebAppQuickLauncher::verticalFractionChanged, [&moves](double) { ++moves; });
  {
    QWidget *orb = launcher.orb();
    const QPointF local(orb->width() / 2.0, orb->height() / 2.0);
    const QPointF start = orb->mapToGlobal(local);
    QMouseEvent press(QEvent::MouseButtonPress, local, start, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(orb, &press);
    const QPointF end = start + QPointF(0, 120);
    QMouseEvent move(QEvent::MouseMove, local + QPointF(0, 120), end, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(orb, &move);
    QMouseEvent release(QEvent::MouseButtonRelease, local + QPointF(0, 120), end, Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(orb, &release);
  }
  CHECK(moves == 1);
  CHECK(launcher.verticalFraction() > 0.5);
  CHECK(launcher.state() != WebAppQuickLauncher::State::Expanded);

  // Suspended (fullscreen / turned off): nothing shown, pointer ignored.
  launcher.setSuspended(true);
  CHECK(!launcher.orb()->isVisible());
  launcher.updatePointer(host.mapToGlobal(QPoint(pageRect.right() - 10, 300)));
  CHECK(launcher.state() == WebAppQuickLauncher::State::Idle);
  launcher.expand();
  CHECK(launcher.state() == WebAppQuickLauncher::State::Idle);
  launcher.setSuspended(false);
  CHECK(launcher.orb()->isVisible());

  // Follows the page's size.
  host.resize(700, 500);
  wait(50);
  const QRect resized(page->mapTo(&host, QPoint(0, 0)), page->size());
  CHECK(launcher.orb()->geometry().right() <= resized.right());
  CHECK(launcher.orb()->geometry().right() >= resized.right() - WebAppQuickLauncher::kHandleWidth - 2);

  // No items: a click does not open an empty fan.
  launcher.setItems({});
  launcher.expand();
  CHECK(launcher.state() != WebAppQuickLauncher::State::Expanded);
}

void testFanLayout() {
  QWidget host;
  auto *layout = new QVBoxLayout(&host);
  layout->setContentsMargins(0, 0, 0, 0);
  auto *page = new QWidget(&host);
  layout->addWidget(page);
  host.resize(600, 400);
  host.show();

  WebAppQuickLauncher launcher(&host, page);
  QPixmap artwork(32, 32);
  const QColor brandColor(210, 37, 90);
  artwork.fill(brandColor);
  QVector<WebAppQuickLauncher::Item> items;
  for (int i = 0; i < 8; ++i) {
    const QString id = QString::number(i);
    items.push_back({id, QIcon(artwork), id});
  }
  launcher.setItems(items);
  const auto checkVisible = [&](const QStringList &expected) {
    QVector<QRect> occupied{launcher.orb()->geometry()};
    QStringList visible;
    for (const auto &item : items) {
      QWidget *button = launcher.itemButton(item.id);
      if (!button->isVisible()) continue;
      visible.append(item.id);
      CHECK(page->rect().contains(button->geometry()));
      CHECK(!button->mask().contains(QPoint(0, 0)));
      CHECK(host.childAt(button->geometry().topLeft()) == page);
      for (const QRect &rect : occupied) CHECK(!rect.intersects(button->geometry()));
      occupied.push_back(button->geometry());
    }
    if (visible != expected) {
      std::cerr << "Fan at " << page->width() << "x" << page->height()
                << " shows [" << visible.join(QStringLiteral(", ")).toStdString()
                << "], expected [" << expected.join(QStringLiteral(", ")).toStdString() << "]\n";
    }
    CHECK(visible == expected);
  };

  launcher.setVerticalFraction(0.0);
  launcher.expand();
  wait(250);
  checkVisible({QStringLiteral("0"), QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3"),
                QStringLiteral("4")});
  QWidget *first = launcher.itemButton(QStringLiteral("0"));
  const QImage rendered = first->grab().toImage();
  CHECK(!rendered.isNull());
  if (!rendered.isNull()) CHECK(rendered.pixelColor(rendered.rect().center()) == brandColor);

  auto *previous = host.findChild<QAbstractButton *>(QStringLiteral("webAppQuickLauncherPrevious"));
  auto *next = host.findChild<QAbstractButton *>(QStringLiteral("webAppQuickLauncherNext"));
  CHECK(previous && next);
  if (!previous || !next) return;
  CHECK(previous->isVisible() && previous->isEnabled());
  CHECK(next->isVisible() && next->isEnabled());
  click(next);
  wait(400);  // Let the 300 ms carousel animation finish before checking visibility.
  // The fan is a circular carousel: paging advances by one item, and both
  // directions remain available at either end.
  checkVisible({QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3"), QStringLiteral("4"),
                QStringLiteral("5")});
  CHECK(previous->isEnabled() && next->isEnabled());
  QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(previous, &enter);
  wait(400);
  checkVisible({QStringLiteral("0"), QStringLiteral("1"), QStringLiteral("2"), QStringLiteral("3"),
                QStringLiteral("4")});

  host.resize(150, 180);
  launcher.setVerticalFraction(1.0);
  wait(250);
  checkVisible({QStringLiteral("0"), QStringLiteral("1")});
  for (auto *button : {previous, next}) {
    CHECK(button->isVisible() && page->rect().contains(button->geometry()));
    CHECK(!button->geometry().intersects(launcher.orb()->geometry()));
  }

  // The shorter viewport has room for one item plus the arc and pager.
  host.resize(150, 135);
  wait(250);
  checkVisible({QStringLiteral("0")});
  CHECK(previous->isVisible() && next->isVisible());

  // Non-Wayland (X11/XWayland/offscreen) overlays must stay opaque native
  // children clipped by setMask() instead of requesting an ARGB child visual
  // via WA_TranslucentBackground (which corrupts XCB backing-store blits).
  if (!QGuiApplication::platformName().startsWith(QLatin1String("wayland"))) {
    QWidget *arc = host.findChild<QWidget *>(QStringLiteral("webAppQuickLauncherArc"));
    CHECK(arc && arc->isVisible());
    CHECK(arc && !arc->testAttribute(Qt::WA_TranslucentBackground));
    CHECK(arc && !arc->mask().isEmpty());
    CHECK(!launcher.orb()->testAttribute(Qt::WA_TranslucentBackground));
    CHECK(!launcher.orb()->mask().isEmpty());
    QWidget *item0 = launcher.itemButton(QStringLiteral("0"));
    CHECK(item0 && !item0->testAttribute(Qt::WA_TranslucentBackground));
    CHECK(item0 && !item0->mask().isEmpty());
    // Simulate keepOverlayAboveNativePage() creating native child winIds.
    if (arc) arc->winId();
    launcher.orb()->winId();
    item0->winId();
    wait(20);
    CHECK(arc && !arc->testAttribute(Qt::WA_TranslucentBackground));
    CHECK(arc && !arc->mask().isEmpty());
    CHECK(!launcher.orb()->testAttribute(Qt::WA_TranslucentBackground));
    CHECK(!launcher.orb()->mask().isEmpty());
    CHECK(!item0->testAttribute(Qt::WA_TranslucentBackground));
    CHECK(!item0->mask().isEmpty());
    const QImage orbRendered = launcher.orb()->grab().toImage();
    CHECK(!orbRendered.isNull());
    if (!orbRendered.isNull()) CHECK(orbRendered.pixelColor(orbRendered.rect().center()).alpha() == 255);
    const QImage arcRendered = arc ? arc->grab().toImage() : QImage();
    CHECK(!arcRendered.isNull());
    if (!arcRendered.isNull()) CHECK(arcRendered.pixelColor(arcRendered.rect().center()).alpha() == 255);
  }

  // Floating ARGB orb (used on composited X11/XWayland) must render with true
  // alpha transparency instead of a 1-bit XShape mask, while keeping circular
  // hit-testing.
  dalinira::webapp::QuickLauncherOrb floatingOrb(&host, true, true);
  floatingOrb.resize(WebAppQuickLauncher::kOrbSize, WebAppQuickLauncher::kOrbSize);
  CHECK(floatingOrb.testAttribute(Qt::WA_TranslucentBackground));
  CHECK(floatingOrb.testAttribute(Qt::WA_ShowWithoutActivating));
  CHECK(floatingOrb.mask().isEmpty());
  CHECK(floatingOrb.containsPoint(floatingOrb.rect().center()));
  CHECK(!floatingOrb.containsPoint(QPoint(0, 0)));
  QImage floatingImage(floatingOrb.size(), QImage::Format_ARGB32_Premultiplied);
  floatingImage.fill(Qt::transparent);
  floatingOrb.render(&floatingImage);
  CHECK(floatingImage.pixelColor(0, 0).alpha() == 0);
  CHECK(floatingImage.pixelColor(floatingImage.rect().center()).alpha() == 255);
}

void testSettings() {
  auto &settings = WebAppQuickLauncherSettings::instance();
  settings.resetToDefaults();
  CHECK(settings.enabled());
  CHECK(settings.items() == WebAppQuickLauncherSettings::knownItems());
  CHECK(settings.order() == WebAppQuickLauncherSettings::knownItems());

  int changes = 0;
  QObject::connect(&settings, &WebAppQuickLauncherSettings::changed, [&changes] { ++changes; });
  settings.setEnabled(false);
  CHECK(!settings.enabled());
  CHECK(changes == 1);
  settings.setEnabled(false);
  CHECK(changes == 1);  // no change, no signal
  settings.setEnabled(true);

  // Hiding an item keeps its place in the order.
  settings.setItems({QStringLiteral("downloads"), QStringLiteral("sound_effects")});
  CHECK(settings.items() == QStringList({QStringLiteral("downloads"), QStringLiteral("sound_effects")}));
  CHECK(settings.order().size() == 3);

  // Reordering moves the shown items with it.
  settings.setOrder({QStringLiteral("sound_effects"), QStringLiteral("song_recognition"), QStringLiteral("downloads")});
  CHECK(settings.items() == QStringList({QStringLiteral("sound_effects"), QStringLiteral("downloads")}));
  CHECK(settings.order().first() == QStringLiteral("sound_effects"));

  // Unknown and repeated ids are dropped; an empty list is a valid choice.
  settings.setItems({QStringLiteral("bogus"), QStringLiteral("downloads"), QStringLiteral("downloads")});
  CHECK(settings.items() == QStringList({QStringLiteral("downloads")}));
  settings.setItems({});
  CHECK(settings.items().isEmpty());
  QSettings().setValue(QStringLiteral("webApps/quickLauncher/items"),
                       QStringList({QStringLiteral("x"), QStringLiteral("song_recognition")}));
  CHECK(settings.items() == QStringList({QStringLiteral("song_recognition")}));

  settings.resetToDefaults();
  CHECK(settings.items() == WebAppQuickLauncherSettings::knownItems());
  CHECK(WebAppQuickLauncherSettings::itemTitleKey(QStringLiteral("downloads")) == QStringLiteral("webapp.quick.downloads"));
}
}  // namespace

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  QCoreApplication::setOrganizationName(QStringLiteral("DaliNiraQuickLauncherTest"));
  QCoreApplication::setApplicationName(QStringLiteral("dalinira-quick-launcher-test"));
  testLauncher();
  testFanLayout();
  testSettings();
  if (failures) {
    std::cerr << failures << " check(s) failed" << std::endl;
    return EXIT_FAILURE;
  }
  std::cout << "web app quick launcher: all checks passed" << std::endl;
  return EXIT_SUCCESS;
}
