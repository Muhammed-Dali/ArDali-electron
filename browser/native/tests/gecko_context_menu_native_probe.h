// Included by the contained GUI worker, after its require()/waitFor() helpers.
// XTEST sends actual server input, including implicit/active pointer grabs.
// Each operation is confined to this test's own windows and popups.
#include <QLibrary>
#include <QCursor>
#include <QClipboard>
#include <QFileDialog>
#include <QPrintDialog>
#include <QPrinter>
#include <QRadioButton>
#include <QScreen>
#include <QTextBrowser>
#include <QWindow>
#include <xcb/xcb.h>
#include "engine/gecko/gecko_presentation_surface.h"
#include "i18n/i18n.h"

static void settleFor(int ms) {
  QElapsedTimer t;
  t.start();
  require(waitFor([&] { return t.elapsed() >= ms; }, ms + 2000), "settle timeout");
}

#include "x11_test_input.h"

// Places and activates the test window; returns Gecko's device pixel ratio
// for the view's host window (page CSS pixels to Qt logical pixels).
static qreal prepareNativeWindow(BrowserWindow *window, GeckoEngineView *view, GeckoSession *session) {
  window->resize(900, 600);
  window->move(10, 10);
  window->activateWindow();
  view->setFocus();
  require(waitFor([&] { return window->isActiveWindow() && view->isHostSelectionConfirmed(); }), "test window not active");
  auto *facts = session->submit(QStringLiteral("test_windows"));
  require(waitFor([&] { return facts->isFinished(); }) && facts->status() == QStringLiteral("completed"), "host display facts unavailable");
  qreal hostRatio = 0;
  for (const auto &display : facts->result().value("data").toObject().value("displays").toArray()) {
    const auto entry = display.toObject();
    if (entry.value("activeTabId").toString() == view->hostTabId()) hostRatio = entry.value("devicePixelRatio").toDouble();
  }
  require(hostRatio > 0 && hostRatio <= 8, "invalid host display scale");
  std::cout << "NATIVE-SCALE qt=" << view->devicePixelRatioF() << " gecko=" << hostRatio << std::endl;
  return hostRatio;
}

static void probeNativeContextMenu(BrowserWindow *window, GeckoEngineView *view,
                                   GeckoSession *session, const std::function<void(const QString &)> &pass) {
  const qreal hostRatio = prepareNativeWindow(window, view, session);
  const auto contentPoint = [&](int x, int y) {
    return QPoint(qRound(x * hostRatio / view->devicePixelRatioF()), qRound(y * hostRatio / view->devicePixelRatioF()));
  };
  X11TestInput input([&] {
    require(window->isVisible() && window->isActiveWindow(), "test window lost activation; native input stopped");
  });
  const auto move = [&](const QPoint &local) {
    require(window->rect().contains(view->mapTo(window, local)), "pointer left test window; click stopped");
    input.moveTo(view, local);
  };
  const auto button = [&](uint8_t detail, bool down) { input.button(detail, down); };
  const auto key = [&](uint32_t sym) { input.key(sym); };
  const auto popup = [] { return qobject_cast<QMenu *>(QApplication::activePopupWidget()); };
  int openAttempt = 0;
  const auto open = [&](const QPoint &local) {
    std::cout << "NATIVE-OPEN " << ++openAttempt << " at " << local.x() << "," << local.y()
              << " existingPopup=" << bool(popup()) << " selected=" << view->isHostSelectionConfirmed()
              << " viewFocus=" << view->hasFocus() << std::endl;
    move(local);
    button(3, true);
    settleFor(150);  // Real held button: GTK's implicit grab is still active.
    button(3, false);
    const bool shown = waitFor([&] { return popup() && popup()->isVisible(); }, 5000);
    if (!shown) {
      auto *inspect = session->submit(QStringLiteral("test_context_menu"),
        {{"tabId", view->hostTabId()}, {"operation", "inspect-input"}, {"x", 0}, {"y", 0}, {"shift", false}});
      if (waitFor([&] { return inspect->isFinished(); }, 3000))
        std::cout << "NATIVE-PAGE-INPUT " << QJsonDocument(inspect->result()).toJson(QJsonDocument::Compact).constData() << std::endl;
      auto *backend = qobject_cast<GeckoBackend *>(EngineBackend::backendForType(EngineType::Gecko));
      std::cout << "NATIVE-OPEN-FAILED " << openAttempt << " selected=" << view->isHostSelectionConfirmed()
                << " viewFocus=" << view->hasFocus() << " document=" << session->view(view->hostTabId())->documentId().toStdString()
                << " surface=" << (backend ? QJsonDocument(backend->surfaceFor(view)->inspect()).toJson(QJsonDocument::Compact).constData() : "none")
                << std::endl;
    }
    require(shown, "native right-click opened no Qt menu");
    const auto all = window->findChildren<QMenu *>(QStringLiteral("geckoContentContextMenu"));
    int visible = 0;
    for (auto *menu : all) if (menu->isVisible()) ++visible;
    require(visible == 1, "multiple content menus remain visible");
    return QPointer<QMenu>(popup());
  };

  const QPoint blank(350, 120);
  auto first = open(blank);
  const QPoint anchor = view->mapToGlobal(blank);
  require((first->pos() - anchor).manhattanLength() <= 8, "menu anchor differs from logical pointer position");
  const WId oldWindow = first->winId();
  move(QPoint(800, 120));
  button(1, true); button(1, false);
  require(waitFor([&] { return !first || !first->isVisible(); }), "outside native left-click did not dismiss menu");
  auto *attrs = xcb_get_window_attributes_reply(input.connection(), xcb_get_window_attributes(input.connection(), oldWindow), nullptr);
  const bool unmapped = !attrs || attrs->map_state != XCB_MAP_STATE_VIEWABLE;
  std::free(attrs);
  require(unmapped, "dismissed menu is still mapped on X11");
  pass(QStringLiteral("real X11 right-click, logical position, outside left-click and native unmap"));

  first = open(blank);
  auto replacement = open(QPoint(800, 120));
  require(replacement != first && (!first || !first->isVisible()), "subsequent native right-click did not replace menu");
  key(0xff1b);  // Escape
  require(waitFor([&] { return !replacement || !replacement->isVisible(); }), "native Escape did not dismiss menu");
  pass(QStringLiteral("real X11 replacement and Escape leave no stale menu"));

  auto link = open(contentPoint(100, 35));
  QAction *copy = nullptr;
  for (auto *action : link->actions())
    if (action->text() == dalinira::i18n::I18n::text(QStringLiteral("context.copy_link_address"))) copy = action;
  require(copy, "link menu has no copy-link action");
  input.click(link, link->actionGeometry(copy).center());
  require(waitFor([&] { return !link || !link->isVisible(); }), "native action did not close menu");
  require(QGuiApplication::clipboard()->text() == QStringLiteral("http://picker.dalinira-picker.test/target?x=1"), "native action did not copy link");
  pass(QStringLiteral("native mouse-selected link action executes and closes menu"));

  auto *select = session->submit(QStringLiteral("test_context_menu"),
      {{"tabId", view->hostTabId()}, {"operation", "select"}, {"x", 100}, {"y", 95}, {"shift", false}});
  require(waitFor([&] { return select->isFinished(); }) && select->status() == QLatin1String("completed"), "selection fixture failed");
  auto selection = open(contentPoint(100, 95));
  require(!selection->actions().isEmpty(), "selection menu is empty");
  selection->setActiveAction(selection->actions().first());
  key(0xff0d);
  require(waitFor([&] { return !selection || !selection->isVisible(); }) &&
          QGuiApplication::clipboard()->text() == QStringLiteral("Selectable words here"), "native selection copy failed");
  pass(QStringLiteral("real X11 selection menu copies selected text and closes"));

  auto navigating = open(blank);
  const QString beforeReload = session->view(view->hostTabId())->documentId();
  view->reload();
  require(waitFor([&] { return !navigating || !navigating->isVisible(); }), "navigation left stale menu");
  require(waitFor([&] {
    return session->view(view->hostTabId())->documentId() != beforeReload && !view->isLoading() &&
           view->title() == QStringLiteral("Gecko context menu fixture");
  }), "reload did not commit and finish a new document");
  pass(QStringLiteral("navigation closes menu and commits a fresh loaded document"));
  auto switching = open(blank);
  window->showSettings();
  require(waitFor([&] { return !switching || !switching->isVisible(); }), "tab switch left stale menu");
  window->switchTab(window->indexOfEngineView(view));
  require(waitFor([&] { return view->isHostSelectionConfirmed(); }), "source tab selection not restored");
  auto closing = open(blank);
  const QString closingTab = view->hostTabId();
  window->closeTab(window->indexOfEngineView(view));
  require(waitFor([&] { return !closing || !closing->isVisible(); }), "closing source tab left stale menu");
  // Closing the last web tab creates a spare about:blank host tab. Its
  // current document must be known before the guarded shutdown snapshot.
  require(waitFor([&] {
    const auto tabs = session->views();
    return !session->view(closingTab) && !tabs.isEmpty() &&
      std::all_of(tabs.begin(), tabs.end(), [](auto *tab) { return !tab->documentId().isEmpty(); });
  }), "source close and replacement host document did not settle");
  require(session->hostIsRunning(), "host exited during menu probe");
  pass(QStringLiteral("native menu closes on navigation, tab switch and source tab close"));
}

// Gecko page tools as a user reaches them: real X11 mouse and keyboard input
// through DaliNira's own menus, dialogs and shortcuts. Menus shown with
// exec() and modal dialogs run their own event loops, so each expected menu
// or dialog is handled by a queued step from a timer inside that loop; any
// other menu or dialog that stays open is closed and fails the probe.
static void probeNativePageTools(BrowserWindow *window, GeckoEngineView *view, GeckoSession *session,
                                 GeckoBackend *gecko, BrowserProfileService *profile, const QString &title,
                                 QJsonObject &evidence, const std::function<void(const QString &)> &pass) {
  using dalinira::i18n::I18n;
  constexpr uint32_t kReturn = 0xff0d, kEscape = 0xff1b, kF5 = 0xffc2, kControl = 0xffe3;
  const qreal hostRatio = prepareNativeWindow(window, view, session);
  const auto contentPoint = [&](int x, int y) {
    return QPoint(qRound(x * hostRatio / view->devicePixelRatioF()), qRound(y * hostRatio / view->devicePixelRatioF()));
  };
  X11TestInput input;

  struct Step {
    QString name;
    std::function<bool(QWidget *)> matches;
    std::function<void(QWidget *)> act;
    int readyTicks = 0;
    bool done = false;
    QString error;
  };
  QList<std::shared_ptr<Step>> steps;
  QString unexpected;
  QElapsedTimer unexpectedSince;
  QTimer stepTimer;
  stepTimer.setInterval(100);
  QObject::connect(&stepTimer, &QTimer::timeout, window, [&] {
    QWidget *shown = QApplication::activePopupWidget();
    if (!shown) shown = QApplication::activeModalWidget();
    if (!shown) { unexpectedSince.invalidate(); return; }
    auto pending = std::find_if(steps.begin(), steps.end(), [](const auto &s) { return !s->done; });
    if (pending != steps.end() && (*pending)->matches(shown)) {
      unexpectedSince.invalidate();
      auto step = *pending;
      // A dialog acts once it is the active window; let the window manager settle.
      const bool ready = qobject_cast<QMenu *>(shown) ? shown->isVisible() : shown->isActiveWindow();
      if (!ready || ++step->readyTicks < 3) return;
      step->done = true;
      stepTimer.stop();  // no re-entry while the step's own input settles
      try {
        step->act(shown);
      } catch (const std::exception &e) {
        step->error = QString::fromUtf8(e.what());
        if (auto *menu = qobject_cast<QMenu *>(shown)) menu->close();
        else if (auto *dialog = qobject_cast<QDialog *>(shown)) dialog->reject();
      }
      stepTimer.start();
      return;
    }
    if (!unexpectedSince.isValid()) { unexpectedSince.start(); return; }
    if (unexpectedSince.elapsed() < 10000) return;
    unexpected = QStringLiteral("%1 \"%2\"").arg(QLatin1String(shown->metaObject()->className()), shown->windowTitle());
    std::cout << "NATIVE-UNEXPECTED " << unexpected.toStdString() << std::endl;
    if (auto *menu = qobject_cast<QMenu *>(shown)) menu->close();
    else if (auto *dialog = qobject_cast<QDialog *>(shown)) dialog->reject();
    else shown->close();
    unexpectedSince.invalidate();
  });
  stepTimer.start();
  const auto expect = [&](const QString &name, std::function<bool(QWidget *)> matches, std::function<void(QWidget *)> act) {
    auto step = std::make_shared<Step>();
    step->name = name;
    step->matches = std::move(matches);
    step->act = std::move(act);
    steps.append(step);
  };
  const auto finishSteps = [&](int ms = 20000) {
    const bool settled = waitFor([&] {
      return std::all_of(steps.begin(), steps.end(), [](const auto &s) { return s->done; }) &&
             !QApplication::activePopupWidget() && !QApplication::activeModalWidget();
    }, ms);
    for (const auto &step : steps) {
      require(step->done, qPrintable(QStringLiteral("%1 never appeared").arg(step->name)));
      require(step->error.isEmpty(), qPrintable(QStringLiteral("%1: %2").arg(step->name, step->error)));
    }
    require(unexpected.isEmpty(), qPrintable(QStringLiteral("unexpected window: ") + unexpected));
    require(settled, "a menu or dialog stayed open");
    steps.clear();
  };
  const auto isMenu = [](QWidget *w) { return qobject_cast<QMenu *>(w) != nullptr; };
  const auto byName = [](const char *name) {
    return [name](QMenu *menu) -> QAction * {
      for (auto *action : menu->actions()) if (action->objectName() == QLatin1String(name)) return action;
      return nullptr;
    };
  };
  const auto byText = [](const char *key) {
    return [key](QMenu *menu) -> QAction * {
      for (auto *action : menu->actions()) if (action->text() == I18n::text(QLatin1String(key))) return action;
      return nullptr;
    };
  };
  // The next menu: a real click on the chosen, enabled item.
  const auto chooseInMenu = [&](const QString &name, std::function<QAction *(QMenu *)> pick) {
    expect(name, isMenu, [&input, pick, name](QWidget *shown) {
      auto *menu = static_cast<QMenu *>(shown);
      QAction *action = pick(menu);
      require(action && action->isEnabled(), qPrintable(name + QStringLiteral(": no enabled menu item")));
      input.click(menu, menu->actionGeometry(action).center());
    });
  };
  // On a Gecko page the button stays down briefly, as a user's does (GTK's
  // implicit grab). A Qt widget whose menu runs exec() on the press gets the
  // release at once: held, it would be released only after the whole menu
  // interaction, over whatever lies under the menu.
  const auto rightClick = [&](QWidget *target, const QPoint &local) {
    input.moveTo(target, local);
    input.button(3, true);
    if (qobject_cast<GeckoEngineView *>(target)) settleFor(150);
    input.button(3, false);
  };
  const auto acceptFileDialog = [&](const QString &name) {
    expect(name, [](QWidget *w) { return qobject_cast<QFileDialog *>(w) != nullptr; },
           [&input](QWidget *) { input.key(kReturn); });  // the proposed name in the private home
  };
  const auto tabCenter = [&](GeckoEngineView *tab) {
    auto *strip = window->tabStrip();
    const QRect r = strip ? strip->tabRect(window->indexOfEngineView(tab)) : QRect();
    require(strip && strip->isVisible() && r.isValid() && strip->rect().contains(r.center()), "tab not visible in the tab strip");
    return r.center();
  };
  const auto selectTab = [&](GeckoEngineView *tab) {
    input.click(window->tabStrip(), tabCenter(tab));
    require(waitFor([&] { return window->currentEngineView() == tab && tab->isHostSelectionConfirmed(); }, 10000),
            "a real click on the tab did not select it");
  };
  const auto isGreen = [](const QColor &c) {
    return std::abs(c.red() - 10) < 6 && std::abs(c.green() - 200) < 6 && std::abs(c.blue() - 30) < 6;
  };
  const QPoint blank = contentPoint(40, 300);
  const QString home = QDir::homePath();
  const auto describe = [&](const char *when) {
    std::cout << "NATIVE-STATE " << when << " current=" << window->tabStrip()->currentIndex()
              << " active=" << (QApplication::activeWindow() ? QApplication::activeWindow()->metaObject()->className() : "none")
              << " focus=" << (QApplication::focusWidget() ? QApplication::focusWidget()->metaObject()->className() : "none");
    for (int i = 0; i < window->tabCount(); ++i) {
      const auto &tab = window->tabInfo(i);
      std::cout << " [" << i << " " << tab.internalId.toStdString() << " " << tab.url.toString().toStdString()
                << (tab.engineView ? " engine" : "") << "]";
    }
    std::cout << std::endl;
  };
  QJsonObject results;

  // Open link in new tab: a background tab after the source.
  const int source = window->indexOfEngineView(view);
  const int tabsBefore = window->tabCount();
  chooseInMenu(QStringLiteral("link menu (open in new tab)"), byName("contextOpenLinkTabAction"));
  rightClick(view, contentPoint(150, 35));
  finishSteps();
  require(waitFor([&] { return window->tabCount() == tabsBefore + 1; }, 5000), "the link menu opened no tab");
  auto *opened = qobject_cast<GeckoEngineView *>(window->tabInfo(source + 1).engineView.data());
  require(opened && window->tabStrip()->currentIndex() == source && window->currentEngineView() == view && !opened->isEngineActive(),
          "Open link in new tab switched away from the source tab");
  require(waitFor([&] { return !opened->hostTabId().isEmpty() && !opened->isLoading() && opened->url().fragment() == QLatin1String("bg") &&
                         opened->title() == title; }, 20000), "the background tab did not load");
  settleFor(500);
  require(window->currentEngineView() == view &&
          session->activeTabId(session->view(view->hostTabId())->windowId()) == view->hostTabId(), "the host selected the background tab");
  selectTab(opened);
  auto picture = std::make_shared<QImage>();
  auto pictureDone = std::make_shared<bool>(false);
  opened->requestSnapshot([picture, pictureDone](const QImage &image) { *picture = image; *pictureDone = true; });
  require(waitFor([&] { return *pictureDone; }, 15000) && !picture->isNull() && isGreen(picture->pixelColor(10, picture->height() / 2)),
          "the background tab does not show its page once selected");
  selectTab(view);
  results.insert("backgroundTab", QJsonObject{{"index", source + 1}, {"url", opened->url().toString()}});
  pass(QStringLiteral("real right-click > Open link in new tab: background tab after the source, source stays selected; a real tab click shows the loaded page"));

  // Save link as: the link reaches DaliNira's download hand-over.
  std::optional<dalinira::engine::EngineDownloadContext> download;
  const auto downloads = QObject::connect(gecko, &GeckoBackend::downloadContextRequested, window,
      [&](const dalinira::engine::EngineDownloadContext &context) { download = context; });
  settleFor(1200);  // past the context-menu report rate window
  chooseInMenu(QStringLiteral("link menu (save link as)"), byName("contextSaveLinkAction"));
  rightClick(view, contentPoint(150, 85));
  finishSteps();
  require(waitFor([&] { return download.has_value(); }, 10000), "Save link as reached no download hand-over");
  QObject::disconnect(downloads);
  require(download->url == QUrl(QStringLiteral("http://picker.dalinira-picker.test/picker?file=report")) &&
          download->sourceEngine == EngineType::Gecko && !download->isPrivate, "Save link as handed over the wrong link");
  results.insert("saveLink", download->url.toString());
  pass(QStringLiteral("real right-click > Save link as hands the link to the download manager"));

  // Reader mode from the page menu, and back with its own exit button.
  settleFor(1200);
  chooseInMenu(QStringLiteral("page menu (reader mode)"), byText("context.reader_mode"));
  rightClick(view, blank);
  finishSteps();
  QPointer<QWidget> reader;
  require(waitFor([&] { reader = window->findChild<QWidget *>(QStringLiteral("reader-mode-page")); return reader && reader->isVisible(); }, 15000),
          "reader mode did not open");
  auto *content = reader->findChild<QTextBrowser *>(QStringLiteral("reader-content"));
  const QString article = content ? content->toPlainText() : QString();
  results.insert("reader", QJsonObject{{"length", article.size()}});
  require(article.contains(QStringLiteral("Reader fixture title")) && article.contains(QStringLiteral("Reader paragraph 41")),
          "reader mode lost the article");
  auto *exit = reader->findChild<QPushButton *>(QStringLiteral("reader-exit-button"));
  require(exit, "reader mode has no exit button");
  input.click(exit, exit->rect().center());
  require(waitFor([&] { return (!reader || !reader->isVisible()) && window->currentEngineView() == view && view->isHostSelectionConfirmed(); }, 10000),
          "reader exit did not return to the page");
  pass(QStringLiteral("real right-click > Reader mode shows the whole article; its exit button returns to the page"));

  // Capture page: the page menu, then the save dialog accepted with Return.
  const QString png = home + QLatin1Char('/') + title + QStringLiteral(".png");
  QFile::remove(png);
  settleFor(1200);
  chooseInMenu(QStringLiteral("page menu (capture page)"), byText("context.capture_page"));
  acceptFileDialog(QStringLiteral("capture save dialog"));
  rightClick(view, blank);
  finishSteps();
  require(waitFor([&] { return QFileInfo(png).size() > 0; }, 15000), "capture wrote no picture");
  const QImage captured(png);
  results.insert("capture", QJsonObject{{"width", captured.width()}, {"height", captured.height()},
                                        {"left", captured.isNull() ? QString() : captured.pixelColor(10, captured.height() / 2).name()}});
  require(!captured.isNull() && captured.width() > 100 && isGreen(captured.pixelColor(10, captured.height() / 2)),
          "the captured picture does not show the page");
  pass(QStringLiteral("real right-click > Capture page, Return in the save dialog: PNG of the rendered page"));

  // Save page (Ctrl+S, the PDF for Gecko) from the focused page.
  const QString pdf = home + QLatin1Char('/') + title + QStringLiteral(".pdf");
  QFile::remove(pdf);
  input.click(view, blank);
  settleFor(300);
  acceptFileDialog(QStringLiteral("save-page PDF dialog"));
  const int tabsBeforePrint = window->tabCount();
  const auto hostTabsBeforePrint = session->views().size();
  input.key('s', {kControl});
  finishSteps();
  require(waitFor([&] { QFile f(pdf); return f.open(QIODevice::ReadOnly) && f.size() > 1000 && f.read(5) == "%PDF-"; }, 60000),
          "Ctrl+S wrote no PDF");
  settleFor(500);
  describe("after the PDF");
  // Gecko prints from a static clone in a hidden browser, never a tab.
  require(window->tabCount() == tabsBeforePrint && session->views().size() == hostTabsBeforePrint &&
          window->currentEngineView() == view, "printing opened a tab");
  results.insert("savePdfBytes", QFileInfo(pdf).size());
  pass(QStringLiteral("real Ctrl+S in the page, Return in the save dialog: a real PDF"));

  // Print (Ctrl+P): DaliNira's print dialog. A real printer is never used:
  // the dialog is accepted only for its print-to-file (PDF) destination.
  QJsonObject print;
  expect(QStringLiteral("print dialog"), [](QWidget *w) { return qobject_cast<QPrintDialog *>(w) != nullptr; },
         [&](QWidget *shown) {
    auto *dialog = static_cast<QPrintDialog *>(shown);
    print.insert("printer", dialog->printer()->printerName());
    print.insert("pdfFormat", dialog->printer()->outputFormat() == QPrinter::PdfFormat);
    QObject::connect(dialog, &QDialog::accepted, window, [&print, dialog] {
      print.insert("outputFile", dialog->printer()->outputFileName());
      print.insert("acceptedPrinter", dialog->printer()->printerName());
    });
    const bool realPrinter = !dialog->printer()->printerName().isEmpty() && dialog->printer()->outputFormat() != QPrinter::PdfFormat;
    print.insert("cancelledRealPrinter", realPrinter);
    input.key(realPrinter ? kEscape : kReturn);
  });
  input.click(view, blank);
  settleFor(300);
  input.key('p', {kControl});
  finishSteps();
  results.insert("print", print);
  evidence.insert("pageToolsX11", results);
  require(!print.value("cancelledRealPrinter").toBool(), "a real printer was offered; the print dialog was cancelled");
  const QString printed = print.value("outputFile").toString();
  require(!printed.isEmpty() && waitFor([&] { QFile f(printed); return f.open(QIODevice::ReadOnly) && f.size() > 1000 && f.read(5) == "%PDF-"; }, 60000),
          "the print dialog's print-to-file wrote no PDF");
  print.insert("bytes", QFileInfo(printed).size());
  settleFor(500);
  require(window->tabCount() == tabsBeforePrint && session->views().size() == hostTabsBeforePrint &&
          window->currentEngineView() == view, "printing opened a tab");
  results.insert("print", print);
  pass(QStringLiteral("real Ctrl+P, Return in the print dialog: Gecko prints to the dialog's PDF file"));

  // Tab mute from the tab's own menu, then unmute.
  settleFor(300);
  chooseInMenu(QStringLiteral("tab menu (mute)"), byText("tab.context.mute"));
  rightClick(window->tabStrip(), tabCenter(view));
  finishSteps();
  require(waitFor([&] { return view->isAudioMuted(); }, 5000), "tab menu did not mute the Gecko tab");
  chooseInMenu(QStringLiteral("tab menu (unmute)"), byText("tab.context.unmute"));
  rightClick(window->tabStrip(), tabCenter(view));
  finishSteps();
  require(waitFor([&] { return !view->isAudioMuted(); }, 5000), "tab menu did not unmute the Gecko tab");
  pass(QStringLiteral("real right-click on the tab > Mute / Unmute site"));

  // View source (Ctrl+U) opens the source in a new tab; Ctrl+W closes it.
  const int tabsBeforeSource = window->tabCount();
  input.click(view, blank);
  settleFor(300);
  input.key('u', {kControl});
  require(waitFor([&] { return window->tabCount() == tabsBeforeSource + 1; }, 10000), "Ctrl+U opened no tab");
  auto *sourceView = qobject_cast<GeckoEngineView *>(window->currentEngineView());
  require(sourceView && sourceView != view, "Ctrl+U did not select the source tab");
  require(waitFor([&] { return !sourceView->isLoading() && sourceView->url().scheme() == QLatin1String("view-source") &&
                         sourceView->isHostSelectionConfirmed(); }, 15000), "the view-source page did not load");
  results.insert("viewSource", sourceView->url().toString());
  settleFor(300);
  input.key('w', {kControl});
  require(waitFor([&] { return window->tabCount() == tabsBeforeSource; }, 10000), "Ctrl+W did not close the source tab");
  pass(QStringLiteral("real Ctrl+U opens the page source in a new tab; real Ctrl+W closes it"));

  // Cookie setting: chosen in Settings with the mouse, checked in the page.
  const auto chooseCookies = [&](const char *optionKey, const QString &policy) {
    window->showSettings(SettingsPage::Category::Content);
    QLabel *row = nullptr;
    require(waitFor([&] {
      row = nullptr;
      for (auto *label : window->findChildren<QLabel *>(QStringLiteral("settings-row-title")))
        if (label->isVisible() && label->text() == I18n::text(QStringLiteral("settings.content.block_cookies"))) row = label;
      return row != nullptr;
    }, 10000), "cookie setting row not shown");
    expect(QStringLiteral("cookie settings dialog"), [](QWidget *w) {
      return w->windowTitle() == I18n::text(QStringLiteral("settings.content.cookie_settings"));
    }, [&input, optionKey](QWidget *dialog) {
      QRadioButton *option = nullptr;
      for (auto *radio : dialog->findChildren<QRadioButton *>())
        if (radio->text() == I18n::text(QLatin1String(optionKey))) option = radio;
      auto *save = dialog->findChild<QPushButton *>(QStringLiteral("primary"));
      require(option && save, "cookie dialog lacks the option or its save button");
      input.click(option, option->rect().center());
      require(waitFor([&] { return option->isChecked(); }, 3000), "a real click did not choose the cookie option");
      input.click(save, save->rect().center());
    });
    input.click(row, row->rect().center());
    finishSteps();
    require(profile->cookiePolicy() == policy, "the cookie dialog did not store the choice");
  };
  const auto pageCookies = [&] {
    selectTab(view);
    const QString before = session->view(view->hostTabId())->documentId();
    input.click(view, blank);
    settleFor(300);
    input.key(kF5);  // a Gecko document keeps the cookie settings it loaded with
    require(waitFor([&] { return !view->isLoading() && session->view(view->hostTabId())->documentId() != before &&
                           view->title() == title; }, 15000), "F5 did not reload the page");
    input.click(view, blank);
    settleFor(300);
    input.key('c');  // the page writes a cookie on this key and shows its cookies
    require(waitFor([&] { return view->title().startsWith(QStringLiteral("cookie=")); }, 10000), "the page did not handle the key");
    return view->title();
  };
  chooseCookies("settings.content.block_all_cookies", QStringLiteral("block_all"));
  const QString blocked = pageCookies();
  chooseCookies("settings.content.allow_all_cookies", QStringLiteral("allow_all"));
  const QString allowed = pageCookies();
  results.insert("cookies", QJsonObject{{"blockAll", blocked}, {"allowAll", allowed}});
  evidence.insert("pageToolsX11", results);
  require(blocked == QLatin1String("cookie=") && allowed == QLatin1String("cookie=pt=1"), "the cookie setting did not reach Gecko");
  profile->setCookiePolicy(QStringLiteral("third_party"));
  pass(QStringLiteral("cookie setting chosen with real clicks in Settings applies to Gecko (block all / allow all, real F5 and key in page)"));

  stepTimer.stop();
  require(session->hostIsRunning(), "host exited during the page-tools probe");
}
