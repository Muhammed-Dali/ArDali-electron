// Native X11 presentation fixture. The embedded window is a plain solid-colour
// XCB window; no Gecko runtime, web process, GPU or page script is started.
#include <QApplication>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QScreen>
#include <QSettings>
#include <QTemporaryDir>
#include <iostream>
#include <sys/resource.h>
#include <xcb/xcb.h>
#include "browser_window.h"
#include "recording_engine_backend.h"
#include "core/browser_profile_service.h"
#include "engine/gecko/gecko_x11_embedder.h"
#include "layout/browser_layout_controller.h"
#include "layout/browser_side_panel.h"

#define CHECK(c) do { if (!(c)) { std::cerr << "Failed at " << __LINE__ << ": " << #c << std::endl; std::exit(1); } } while (false)
static void settle(int ms = 150) {
  QElapsedTimer timer; timer.start();
  while (timer.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 10);
}

int main(int argc, char **argv) {
  const rlimit noCore{0, 0}; setrlimit(RLIMIT_CORE, &noCore);
  qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &message) {
    std::cerr << message.toStdString() << std::endl;
  });
  auto *probe = xcb_connect(nullptr, nullptr);
  const bool displayAvailable = !xcb_connection_has_error(probe);
  xcb_disconnect(probe);
  if (!displayAvailable) {
    std::cout << "SKIP: the private X11 display could not be opened\n";
    return 77;
  }
  QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
  QApplication app(argc, argv);
  CHECK(QApplication::platformName() == QLatin1String("xcb"));
  dalinira::test::ScopedRecordingBackend backend;
  QSettings().setValue(QStringLiteral("browser/layout"), QStringLiteral("classic"));
  QSettings().setValue(QStringLiteral("browser/sidePanelAutoHide"), false);
  QTemporaryDir directory;
  BrowserProfileService profile(directory.path(), nullptr);
  BrowserServices services; services.profileService = &profile;
  BrowserWindow window(services);
  window.move(20, 20); window.resize(1000, 700); window.show();
  const int tab = window.addNewTab(QUrl(QStringLiteral("https://native-fixture.example/")));
  auto *view = window.tabInfo(tab).engineView.data();
  auto *panel = window.findChild<dalinira::layout::BrowserSidePanel *>();
  auto *address = window.findChild<QLineEdit *>(QStringLiteral("omnibox"));
  CHECK(view && panel && address);
  view->setAutoFillBackground(true);
  QPalette pagePalette = view->palette();
  pagePalette.setColor(QPalette::Window, QColor(18, 24, 32));
  view->setPalette(pagePalette);
  int screenIndex = 0;
  xcb_connection_t *connection = xcb_connect(nullptr, &screenIndex);
  CHECK(!xcb_connection_has_error(connection));
  auto it = xcb_setup_roots_iterator(xcb_get_setup(connection));
  while (screenIndex-- > 0) xcb_screen_next(&it);
  const xcb_window_t foreign = xcb_generate_id(connection);
  const uint32_t background = 0x00bb44;
  xcb_create_window(connection, XCB_COPY_FROM_PARENT, foreign, it.data->root, 0, 0, 800, 600, 0,
                    XCB_WINDOW_CLASS_INPUT_OUTPUT, it.data->root_visual, XCB_CW_BACK_PIXEL, &background);
  xcb_map_window(connection, foreign); xcb_flush(connection);
  dalinira::engine::GeckoX11Embedder embedder;
  embedder.setClickToFocus(false);
  dalinira::engine::GeckoX11Embedder::HostWindow host; host.window = foreign;
  QWidget *container = embedder.embed(host, view);
  CHECK(container);
  container->setGeometry(view->rect()); container->show(); settle();
  const auto restack = [&] {
    for (QWidget *overlay : window.findChildren<QWidget *>())
      if (overlay->property("daliniraNativeOverlay").toBool()) embedder.keepBelowOverlay(overlay);
  };
  QObject::connect(&embedder, &dalinira::engine::GeckoPresentationBackend::embeddedStackingChanged,
                   &window, restack);
  const auto verify = [&](const char *phase) {
    settle(); container->setGeometry(view->rect()); settle();
    // Mimic a host re-raising its window after navigation. Use production's
    // registered overlay policy, never a fixture-only raise of the sidebar.
    const uint32_t above = XCB_STACK_MODE_ABOVE;
    xcb_configure_window(connection, foreign, XCB_CONFIG_WINDOW_STACK_MODE, &above);
    xcb_flush(connection); settle(); restack(); settle();
    CHECK(panel->isVisible() && address->isVisible());
    const QImage expected = address->grab().toImage();
    const QPoint sample(expected.width() / 2, 4);
    const QPoint global = address->mapToGlobal(sample);
    const QImage screen = window.screen()->grabWindow(0).toImage();
    const QColor actual = screen.pixelColor(global - window.screen()->geometry().topLeft());
    const QColor wanted = expected.pixelColor(sample);
    std::cout << phase << " address: actual " << actual.name().toStdString()
              << " expected " << wanted.name().toStdString() << std::endl;
    if (actual.rgb() != wanted.rgb()) screen.save(QStringLiteral("/tmp/dalinira-native-sidebar-failure.png"));
    CHECK(actual.rgb() == wanted.rgb());
  };
  for (auto mode : {dalinira::layout::BrowserLayoutMode::VerticalTabsLeft,
                    dalinira::layout::BrowserLayoutMode::FloatingSidebar,
                    dalinira::layout::BrowserLayoutMode::VerticalTabsRight,
                    dalinira::layout::BrowserLayoutMode::FloatingSidebar}) {
    window.applyLayoutMode(mode);
    window.layoutController()->setAutoHideEnabled(false);
    verify("docked");
    const QPoint middle = view->mapToGlobal(view->rect().center());
    xcb_warp_pointer(connection, XCB_NONE, it.data->root, 0, 0, 0, 0, middle.x(), middle.y());
    xcb_flush(connection); settle();
    window.layoutController()->setAutoHideEnabled(true);
    window.layoutController()->setNewTabActive(false, false);
    settle(500);
    CHECK(window.layoutController()->sidePanelState() == dalinira::layout::SidePanelState::Collapsed);
    auto *edge = window.findChild<QWidget *>(QStringLiteral("sidePanelRevealEdge"));
    CHECK(edge && edge->isVisible());
    const uint32_t raised = XCB_STACK_MODE_ABOVE;
    xcb_configure_window(connection, foreign, XCB_CONFIG_WINDOW_STACK_MODE, &raised);
    xcb_flush(connection); settle(); restack(); settle();
    const QPoint hover = edge->mapToGlobal(edge->rect().center());
    xcb_warp_pointer(connection, XCB_NONE, it.data->root, 0, 0, 0, 0, hover.x(), hover.y());
    xcb_flush(connection); settle(250);
    CHECK(window.layoutController()->sidePanelState() == dalinira::layout::SidePanelState::Revealed);
    CHECK(edge->isVisible()); // The floating card's edge gap must also report Leave.
    verify("overlay");
    view->load(QUrl(QStringLiteral("https://search-result.example/")));
    CHECK(address->text() == view->url().toString());
    verify("after navigation");
    const QPoint leave = view->mapToGlobal(view->rect().center());
    xcb_warp_pointer(connection, XCB_NONE, it.data->root, 0, 0, 0, 0, leave.x(), leave.y());
    xcb_flush(connection); settle(650);
    CHECK(window.layoutController()->sidePanelState() == dalinira::layout::SidePanelState::Collapsed);
    CHECK(edge->isVisible());
  }
  // Reuse the foreign surface across fresh New Tabs, as Gecko does. Check
  // pixels as well as map state: a mapped page can be covered by a Qt native
  // ancestor after the stack changes or the sidebar docks.
  for (int i = 0; i < 3; ++i) {
    window.applyLayoutMode(dalinira::layout::BrowserLayoutMode::FloatingSidebar);
    window.layoutController()->setAutoHideEnabled(true);
    window.switchTab(tab);
    container->setParent(view);
    container->setGeometry(view->rect()); container->show(); container->raise();
    window.layoutController()->setNewTabActive(false, false);
    settle(250);
    const int fresh = window.addNewTab(QUrl(QStringLiteral("dalinira://newtab/")), -1, false, {}, false);
    auto *freshView = window.tabInfo(fresh).engineView.data();
    CHECK(freshView);
    freshView->setAutoFillBackground(true);
    freshView->setPalette(pagePalette);
    window.switchTab(fresh);
    container->setParent(freshView);
    container->setGeometry(freshView->rect()); container->show(); container->raise();
    window.layoutController()->setNewTabActive(true, false);
    settle(250);
    container->setGeometry(freshView->rect());
    settle();
    const QPoint center = freshView->mapToGlobal(freshView->rect().center());
    const QImage pixels = window.screen()->grabWindow(0).toImage();
    const QColor actual = pixels.pixelColor(center - window.screen()->geometry().topLeft());
    std::cout << "new tab " << i << " page pixel " << actual.name().toStdString() << std::endl;
    CHECK(actual == QColor(0, 187, 68));
  }
  // A native Qt page backing can sit between the sidebar and the imported
  // page after a stack/reparent. Restoring the sidebar must not lower the
  // imported page beneath that opaque backing.
  window.applyLayoutMode(dalinira::layout::BrowserLayoutMode::FloatingSidebar);
  window.layoutController()->setAutoHideEnabled(true);
  window.currentEngineView()->load(QUrl(QStringLiteral("https://stacking.example/")));
  window.layoutController()->setNewTabActive(false, false);
  settle(500);
  window.layoutController()->revealForKeyboard();
  address->setFocus(Qt::OtherFocusReason);
  settle(250);
  auto *active = window.currentEngineView();
  CHECK(active && panel->isVisible());
  QWidget backing(&window);
  backing.setGeometry(QRect(active->mapTo(&window, QPoint()), active->size()));
  backing.setAutoFillBackground(true);
  backing.setPalette(pagePalette);
  backing.winId(); backing.show();
  QWidget popupOverlay(&window);
  popupOverlay.setProperty("daliniraNativeOverlay", true);
  popupOverlay.setGeometry(backing.geometry().adjusted(backing.width() - 40, 0, 0, -backing.height() + 40));
  popupOverlay.winId(); popupOverlay.show();
  settle();
  const uint32_t popupAbovePanel[] = {static_cast<uint32_t>(panel->winId()), XCB_STACK_MODE_ABOVE};
  xcb_configure_window(connection, static_cast<xcb_window_t>(popupOverlay.winId()),
                       XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE, popupAbovePanel);
  const uint32_t backingAbovePanel[] = {static_cast<uint32_t>(popupOverlay.winId()), XCB_STACK_MODE_ABOVE};
  xcb_configure_window(connection, static_cast<xcb_window_t>(backing.winId()),
                       XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE, backingAbovePanel);
  const uint32_t above = XCB_STACK_MODE_ABOVE;
  xcb_configure_window(connection, foreign, XCB_CONFIG_WINDOW_STACK_MODE, &above);
  xcb_flush(connection); settle(); restack(); settle();
  const QPoint pageCenter = active->mapToGlobal(active->rect().center());
  const QImage finalPixels = window.screen()->grabWindow(0).toImage();
  const QColor finalColor = finalPixels.pixelColor(pageCenter - window.screen()->geometry().topLeft());
  std::cout << "page above native Qt backing: " << finalColor.name().toStdString() << std::endl;
  CHECK(finalColor == QColor(0, 187, 68));
  const QImage addressPixels = address->grab().toImage();
  CHECK(panel->isVisible() && address->isVisible());
  const QPoint addressSample(addressPixels.width() / 2, 4);
  std::cout << "backing sidebar pixel actual="
            << finalPixels.pixelColor(address->mapToGlobal(addressSample) - window.screen()->geometry().topLeft()).name().toStdString()
            << " expected=" << addressPixels.pixelColor(addressSample).name().toStdString() << std::endl;
  auto *tree = xcb_query_tree_reply(connection, xcb_query_tree(connection, window.winId()), nullptr);
  CHECK(tree);
  QList<xcb_window_t> siblings;
  const auto *children = xcb_query_tree_children(tree);
  for (int i = 0; i < xcb_query_tree_children_length(tree); ++i) siblings.append(children[i]);
  free(tree);
  std::cout << "native ids: page=" << foreign << " panel=" << panel->winId()
            << " address=" << address->internalWinId() << " backing=" << backing.winId()
            << " popup=" << popupOverlay.winId() << std::endl;
  for (auto sibling : siblings) {
    auto *widget = QWidget::find(sibling);
    std::cout << "sibling " << sibling << " " << (widget ? widget->objectName().toStdString() : "foreign")
              << " overlay=" << (widget && widget->property("daliniraNativeOverlay").toBool()) << std::endl;
  }
  CHECK(finalPixels.pixelColor(address->mapToGlobal(addressSample) - window.screen()->geometry().topLeft()) ==
        addressPixels.pixelColor(addressSample));
  CHECK(siblings.indexOf(foreign) < siblings.indexOf(panel->winId()));
  CHECK(siblings.indexOf(panel->winId()) < siblings.indexOf(popupOverlay.winId()));
  popupOverlay.hide();
  backing.hide();
  // Qt's native reparent/show work can unmap the imported window after the
  // initial presentation, while QWidget still reports its container visible.
  xcb_unmap_window(connection, foreign); xcb_flush(connection); settle();
  CHECK(container->isVisible());
  CHECK(!embedder.inspect(&window, container).value("viewable").toBool());
  embedder.synchronizePresentation(container);
  restack(); settle();
  CHECK(embedder.inspect(&window, container).value("viewable").toBool());
  const QImage remapped = window.screen()->grabWindow(0).toImage();
  CHECK(remapped.pixelColor(pageCenter - window.screen()->geometry().topLeft()) == QColor(0, 187, 68));
  embedder.forget(); delete container;
  xcb_destroy_window(connection, foreign); xcb_flush(connection); xcb_disconnect(connection);
  std::cout << "PASS: native sidebar controls stay painted above a foreign window after navigation/restacking\n";
}
