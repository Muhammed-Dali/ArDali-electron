// Top-chrome design check, engine-free (offscreen QPA, recording backend).
// Saves QWidget::grab() PNGs of dark/light x classic/side-panel x
// normal/maximized windows (plus hover and focus states) at device pixel
// ratio 1 and 2, and asserts the design's geometry and colour rules.
//
//   DALINIRA_CHROME_DESIGN_OUT     output directory (default: chrome-design)
//   DALINIRA_CHROME_DESIGN_ASSERT  "0" = record only (baseline), otherwise
//                                  the design assertions are enforced.
// Render sanity (text and icons actually painted) is always enforced.
#include "core/browser_ui_metrics.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QMouseEvent>
#include <QProcess>
#include <QProgressBar>
#include <QSettings>
#include <QToolButton>
#include <QTemporaryDir>
#include <QThread>
#include <cmath>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QUrl>
#include <QElapsedTimer>
#include <functional>
#include <memory>
#include <iostream>
#include "browser_window.h"
#include "recording_engine_backend.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "desktop_tabs/tab_drag_controller.h"
#include "desktop_tabs/tab_appearance.h"
#include "desktop_tabs/tab_group_popup.h"
#include "layout/browser_layout.h"
#include "window/caption_button.h"

namespace {
using dalinira::layout::AppearanceTheme;
using dalinira::layout::BrowserLayoutMode;

int g_failures = 0;
bool g_enforce = true;
QString g_outDir;

void report(bool ok, const QString &what) {
  if (ok) return;
  std::cerr << (g_enforce ? "FAIL " : "WOULD-FAIL ") << what.toStdString() << '\n';
  if (g_enforce) ++g_failures;
}
#define DESIGN(cond, what) report((cond), QStringLiteral("%1 [%2]").arg(what, g_context))
#define SANITY(cond, what) do { if (!(cond)) { std::cerr << "FAIL sanity " << QString(what).toStdString() << " [" << g_context.toStdString() << "]\n"; ++g_failures; } } while (false)

QString g_context;

void settle(int ms = 0) {
  for (int i = 0; i < 5; ++i) QApplication::processEvents();
  if (ms > 0) {
    QThread::msleep(ms);
    for (int i = 0; i < 5; ++i) QApplication::processEvents();
  }
}

QColor px(const QImage &image, QPoint logical) {
  const qreal dpr = image.devicePixelRatio();
  return image.pixelColor(QPoint(int(logical.x() * dpr + dpr / 2), int(logical.y() * dpr + dpr / 2)));
}

QPoint inWindow(QWidget *w, QWidget *window, QPoint p = QPoint(0, 0)) { return w->mapTo(window, p); }

struct Variant {
  AppearanceTheme theme;
  BrowserLayoutMode layout;
  bool maximized;
  QSize size;
  QString state;  // "rest", "tabhover", "omnifocus", "hovermin", "hovermax", "hoverclose"
};

QString nameOf(const Variant &v, int dpr) {
  return QStringLiteral("%1-%2-%3-%4x%5-%6-%7x")
      .arg(v.theme == AppearanceTheme::Dark ? "dark" : "light",
           v.layout == BrowserLayoutMode::Classic ? "classic" : "sidepanel",
           v.maximized ? "maximized" : "normal")
      .arg(v.size.width()).arg(v.size.height())
      .arg(v.state).arg(dpr);
}

double relLum(const QColor &c) {
  const auto f = [](double v) { return v <= 0.03928 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
  return 0.2126 * f(c.redF()) + 0.7152 * f(c.greenF()) + 0.0722 * f(c.blueF());
}
double contrastRatio(const QColor &a, const QColor &b) {
  double l1 = relLum(a), l2 = relLum(b);
  if (l1 < l2) std::swap(l1, l2);
  return (l1 + 0.05) / (l2 + 0.05);
}
// Strongest contrast of any pixel of a logical rect against a surface colour.
double bestContrast(const QImage &image, const QRect &rect, const QColor &surface) {
  double best = 1.0;
  for (int y = rect.top(); y <= rect.bottom(); ++y)
    for (int x = rect.left(); x <= rect.right(); ++x)
      best = std::max(best, contrastRatio(px(image, QPoint(x, y)), surface));
  return best;
}

QWidget *child(QWidget *window, const char *name) {
  return window->findChild<QWidget *>(QString::fromLatin1(name));
}

// Order and 4px spacing of the leading toolbar controls (classic layout).
void checkToolbarOrder(BrowserWindow &window, const QString &label) {
  QWidget *back = child(&window, "backBtn"), *fwd = child(&window, "forwardBtn"),
          *reload = child(&window, "reloadBtn"), *bookmark = child(&window, "bookmark-button"),
          *omnibox = child(&window, "omnibox");
  if (!(back && fwd && reload && bookmark && omnibox && back->isVisible() && omnibox->isVisible())) {
    DESIGN(false, label + QStringLiteral(": leading toolbar controls visible"));
    return;
  }
  const auto left = [&](QWidget *w) { return inWindow(w, &window).x(); };
  const auto gap = [&](QWidget *a, QWidget *b) { return left(b) - (left(a) + a->width()); };
  DESIGN(left(back) < left(fwd) && left(fwd) < left(reload) && left(reload) < left(bookmark) && left(bookmark) < left(omnibox),
         label + QStringLiteral(": button order back, forward, reload, bookmark, address"));
  DESIGN(gap(back, fwd) == 4 && gap(fwd, reload) == 4 && gap(reload, bookmark) == 4 && gap(bookmark, omnibox) == 4,
         label + QStringLiteral(": 4px gaps"));
}

// The load line: 2px, full width, on the last rows of the chrome directly
// above the page area (parked off-screen when there is no chrome above).
void checkProgressLine(BrowserWindow &window, const QString &label) {
  auto *bar = window.findChild<QProgressBar *>(QStringLiteral("loadProgressBar"));
  QWidget *body = child(&window, "bodyContainer");
  QWidget *page = child(&window, "pageStack");
  QWidget *central = window.centralWidget();
  if (!bar || !body || !page || !central) { DESIGN(false, label + QStringLiteral(": progress line widgets found")); return; }
  const QPoint p = inWindow(bar, &window);
  const QPoint b = inWindow(body, &window);
  DESIGN(bar->height() == 2, label + QStringLiteral(": progress line height %1").arg(bar->height()));
  DESIGN(p.x() == 0 && bar->width() == central->width(), label + QStringLiteral(": progress line full width"));
  DESIGN(p.y() + 2 == b.y(), label + QStringLiteral(": progress line bottom %1 vs page area top %2").arg(p.y() + 2).arg(b.y()));
  DESIGN(inWindow(page, &window).y() >= p.y() + 2, label + QStringLiteral(": progress line above the page area"));
}

bool runVariant(const Variant &v, int dpr) {
  g_context = nameOf(v, dpr);
  QSettings().clear();
  dalinira::layout::setPersistedAppearanceTheme(v.theme);
  dalinira::layout::applyApplicationTheme(qobject_cast<QApplication *>(QCoreApplication::instance()), v.theme);
  dalinira::layout::setPersistedLayoutMode(v.layout);

  QTemporaryDir dir;
  if (!dir.isValid()) return false;
  BrowserProfileService profile(dir.path(), nullptr);
  TabManager tabs;
  BrowserServices services;
  services.profileService = &profile;
  services.tabManager = &tabs;
  BrowserWindow window(services);

  const QStringList titles{
      QStringLiteral("DaliNira"), QStringLiteral("Inbox (3) - Mail"),
      QStringLiteral("Qt 6 documentation - QWidget Class Reference"),
      QStringLiteral("GitHub"), QStringLiteral("Wikipedia")};
  for (int i = 0; i < titles.size(); ++i)
    window.addNewTab(QUrl(QStringLiteral("https://example.org/%1").arg(i)), -1, i == 0, titles[i]);
  const bool manyTabs = v.state == QLatin1String("manytabs") || v.state == QLatin1String("manytabs30");
  if (manyTabs) {
    const int extra = v.state == QLatin1String("manytabs30") ? 25 : 8;
    for (int i = 0; i < extra; ++i)
      window.addNewTab(QUrl(QStringLiteral("https://example.org/more%1").arg(i)), -1, false,
                       QStringLiteral("Another open page number %1").arg(i + 1));
  }
  window.tabStrip()->setCurrentIndex(2);

  window.resize(v.size);
  window.show();
  settle(50);
  if (v.maximized) {
    auto *maxB = child(&window, "captionMaximize");
    if (maxB) static_cast<QAbstractButton *>(maxB)->click();
    settle(50);
    SANITY(window.isMaximized(), "window is maximized");
  } else {
    window.resize(v.size);
    settle(50);
  }

  auto *topBar = child(&window, "topBar");
  auto *navBar = child(&window, "navBar");
  auto *omnibox = child(&window, "omnibox");
  auto *searchBtn = child(&window, "tabSearchBtn");
  auto *minB = child(&window, "captionMinimize");
  auto *maxB = child(&window, "captionMaximize");
  auto *closeB = child(&window, "captionClose");
  auto *page = child(&window, "pageStack");
  auto *progress = window.findChild<QProgressBar *>(QStringLiteral("loadProgressBar"));
  if (!topBar || !navBar || !omnibox || !searchBtn || !minB || !maxB || !closeB || !page) {
    std::cerr << "FAIL missing chrome widget [" << g_context.toStdString() << "]\n";
    ++g_failures;
    return false;
  }

  // State setup.
  if (v.state == QLatin1String("tabhover") && v.layout == BrowserLayoutMode::Classic) {
    const QRect r = window.tabStrip()->tabRect(3);
    QMouseEvent move(QEvent::MouseMove, QPointF(r.center()), QPointF(window.tabStrip()->mapToGlobal(r.center())),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(window.tabStrip(), &move);
    window.tabStrip()->setAttribute(Qt::WA_UnderMouse, true);
    settle(300);
  } else if (v.state == QLatin1String("omnifocus")) {
    window.activateWindow();
    omnibox->setFocus(Qt::MouseFocusReason);
    settle(50);
  } else if (v.state.startsWith(QLatin1String("hover")) && v.state != QLatin1String("hover")) {
    QWidget *target = v.state == QLatin1String("hovermin") ? minB : v.state == QLatin1String("hovermax") ? maxB : closeB;
    if (v.state != QLatin1String("tabhover")) {
      target->setAttribute(Qt::WA_UnderMouse, true);
      target->update();
      settle(50);
    }
  }

  // Grab and save.
  const QPixmap full = window.grab();
  const QImage image = full.toImage();
  const bool saveTop = true;
  QDir().mkpath(g_outDir);
  const QString base = g_outDir + QLatin1Char('/') + nameOf(v, dpr);
  const int topH = int(140 * image.devicePixelRatio());
  bool saved = image.save(base + QStringLiteral("-full.png"));
  if (saveTop) saved = image.copy(0, 0, image.width(), qMin(topH, image.height())).save(base + QStringLiteral("-top.png")) && saved;
  SANITY(saved, "PNG saved");

  // Render sanity: fonts and icons must have been painted.
  {
    QWidget *back = child(&window, "backBtn");
    const QPoint o = inWindow(back, &window);
    const QColor surface = px(image, o + QPoint(0, 0));
    int differing = 0;
    for (int y = 0; y < back->height(); ++y)
      for (int x = 0; x < back->width(); ++x)
        if (px(image, o + QPoint(x, y)) != surface) ++differing;
    SANITY(differing >= 12, "back-button icon rendered under offscreen QPA");
  }
  if (v.layout == BrowserLayoutMode::Classic) {
    const QRect tab = window.tabStrip()->tabRect(2);
    const QPoint o = inWindow(window.tabStrip(), &window);
    const QRect r = tab.translated(o);
    const QColor body = px(image, QPoint(r.center().x(), r.top() + 6));
    int differing = 0;
    for (int y = r.top() + 10; y < r.bottom() - 8; ++y)
      for (int x = r.left() + 20; x < r.right() - 30; ++x)
        if (px(image, QPoint(x, y)) != body) ++differing;
    SANITY(differing >= 30, "active tab title text rendered under offscreen QPA");
  }

  // Closed-form design assertions.
  const bool classic = v.layout == BrowserLayoutMode::Classic;
  const QPoint navOrigin = inWindow(navBar, &window);
  const QColor toolbar = px(image, QPoint(navOrigin.x() + 2, navOrigin.y() + 2));
  const bool dark = v.theme == AppearanceTheme::Dark;

  // Caption cells: width, full strip height, corner.
  const int expectedCaptionW = v.layout == BrowserLayoutMode::Classic ? 44 : 38;
  for (QWidget *b : {minB, maxB, closeB}) {
    DESIGN(b->width() == expectedCaptionW, QStringLiteral("caption cell width %1 != %2").arg(b->width()).arg(expectedCaptionW));
    DESIGN(b->height() == topBar->height(), QStringLiteral("caption cell height %1 != strip %2").arg(b->height()).arg(topBar->height()));
    DESIGN(inWindow(b, &window).y() == 0, "caption cell top at window top");
  }
  DESIGN(inWindow(closeB, &window).x() + closeB->width() == window.width(), "close cell reaches the right window edge");

  // Vertical centres: tab-search button, tab strip content, caption cells.
  {
    const int barCentre = topBar->height() / 2;
    const int searchC = inWindow(searchBtn, topBar).y() + searchBtn->height() / 2;
    const bool searchVisible = searchBtn->isVisible();
    const int captionC = inWindow(minB, topBar).y() + minB->height() / 2;
    DESIGN(!searchVisible || std::abs(searchC - barCentre) <= 1, QStringLiteral("tab-search centre %1 vs bar %2").arg(searchC).arg(barCentre));
    DESIGN(std::abs(captionC - barCentre) <= 1, QStringLiteral("caption centre %1 vs bar %2").arg(captionC).arg(barCentre));
    if (v.layout == BrowserLayoutMode::Classic) {
      const QRect tab = window.tabStrip()->tabRect(2);
      const int tabC = inWindow(window.tabStrip(), topBar).y() + tab.center().y();
      DESIGN(std::abs(tabC - barCentre) <= 1, QStringLiteral("tab centre %1 vs bar %2").arg(tabC).arg(barCentre));
    }
  }

  // Active tab merges into the toolbar (classic only).
  if (v.layout == BrowserLayoutMode::Classic) {
    const QRect r = window.tabStrip()->tabRect(2).translated(inWindow(window.tabStrip(), &window));
    const QColor body = px(image, QPoint(r.center().x(), r.top() + 6));
    DESIGN(body == toolbar, QStringLiteral("active tab body %1 != toolbar %2").arg(body.name(), toolbar.name()));
    const int seamTop = inWindow(topBar, &window).y() + topBar->height() - 8;
    const int seamBottom = navOrigin.y() + 4;
    int seamRows = 0;
    for (int y = seamTop; y < seamBottom; ++y) {
      bool differs = false;
      for (int x = r.left() + 14; x < r.right() - 14; ++x)
        if (px(image, QPoint(x, y)) != toolbar) { differs = true; break; }
      if (differs) ++seamRows;
    }
    DESIGN(seamRows == 0, QStringLiteral("%1 seam rows between active tab and toolbar").arg(seamRows));
  }

  // Omnibox is a pill.
  if (v.layout == BrowserLayoutMode::Classic && v.state != QLatin1String("omnifocus")) {
    const QPoint o = inWindow(omnibox, &window);
    const int w = omnibox->width(), h = omnibox->height();
    for (QPoint corner : {QPoint(0, 0), QPoint(w - 1, 0), QPoint(0, h - 1), QPoint(w - 1, h - 1)})
      DESIGN(px(image, o + corner) == toolbar, QStringLiteral("omnibox corner %1,%2 not toolbar surface").arg(corner.x()).arg(corner.y()));
    // Brave's compact field (BrowserChromeMetrics::omniboxHeight), a capsule.
    DESIGN(h == dalinira::ui::BrowserChromeMetrics::omniboxHeight, QStringLiteral("omnibox height %1").arg(h));
    const QColor fill = px(image, o + QPoint(w * 3 / 4, h / 2));
    DESIGN(fill == QColor(dark ? QStringLiteral("#1c1b22") : QStringLiteral("#f3f6fa")), QStringLiteral("omnibox fill %1").arg(fill.name()));
  }

  // Leading toolbar buttons sit on the 4px spacing scale, hidden ones reserve nothing.
  if (classic && v.state == QLatin1String("rest")) {
    QWidget *back = child(&window, "backBtn"), *fwd = child(&window, "forwardBtn"),
            *reload = child(&window, "reloadBtn"), *bookmark = child(&window, "bookmark-button");
    if (back && fwd && reload && bookmark) {
      const auto gap = [&](QWidget *a, QWidget *b) { return inWindow(b, &window).x() - (inWindow(a, &window).x() + a->width()); };
      DESIGN(gap(back, fwd) == 4 && gap(fwd, reload) == 4, "back/forward/reload spacing is 4");
      DESIGN(gap(reload, bookmark) == 4, QStringLiteral("reload->bookmark gap %1").arg(gap(reload, bookmark)));
      DESIGN(gap(bookmark, omnibox) == 4, QStringLiteral("bookmark->omnibox gap %1").arg(gap(bookmark, omnibox)));
    } else {
      DESIGN(false, "leading toolbar buttons found");
    }

    // Every toolbar icon button: 32x32 and the same rounded-square hover shape.
    for (QToolButton *button : navBar->findChildren<QToolButton *>(QString(), Qt::FindDirectChildrenOnly)) {
      if (!button->isVisible()) continue;
      const QString name = button->objectName();
      DESIGN(button->width() == 32 && button->height() == 32, QStringLiteral("%1 size %2x%3").arg(name).arg(button->width()).arg(button->height()));
      if (!button->isEnabled()) continue;  // a disabled button has no hover state
      button->setAttribute(Qt::WA_UnderMouse, true);
      button->update();
      settle(10);
      const QImage hover = window.grab().toImage();
      button->setAttribute(Qt::WA_UnderMouse, false);
      button->update();
      const QPoint o = inWindow(button, &window);
      const QColor outside = px(hover, o + QPoint(-2, 16));
      DESIGN(px(hover, o + QPoint(1, 1)) == outside, QStringLiteral("%1 hover corner not rounded").arg(name));
      DESIGN(px(hover, o + QPoint(3, 3)) != outside, QStringLiteral("%1 hover is not a rounded square (radius 8)").arg(name));
      DESIGN(px(hover, o + QPoint(16, 1)) != outside, QStringLiteral("%1 hover top edge").arg(name));
    }
    settle(10);

    // The active tab's accent line: exactly 2 logical px of the accent colour.
    const QRect r = window.tabStrip()->tabRect(2).translated(inWindow(window.tabStrip(), &window));
    const QColor accent = dark ? QColor(QStringLiteral("#8ab4f8")) : QColor(QStringLiteral("#1873d1"));
    const int y0 = r.top() + 2;
    const int x = r.center().x();
    DESIGN(px(image, QPoint(x, y0)) == accent && px(image, QPoint(x, y0 + 1)) == accent, "accent line rows");
    DESIGN(px(image, QPoint(x, y0 - 1)) != accent && px(image, QPoint(x, y0 + 2)) != accent, "accent line is exactly 2px");
    const QPoint p1(x - 20, y0), p2(x + 20, y0);
    DESIGN(px(image, p1) == accent && px(image, p2) == accent, "accent line is uniform along the straight segment");
  }

  // The side-panel address field is a pill as well.
  if (!classic && v.state == QLatin1String("rest")) {
    const QPoint o = inWindow(omnibox, &window);
    const QColor outside = px(image, o + QPoint(-3, 0));
    DESIGN(omnibox->height() == 32, QStringLiteral("side-panel address height %1").arg(omnibox->height()));
    for (QPoint corner : {QPoint(0, 0), QPoint(omnibox->width() - 1, 0), QPoint(0, omnibox->height() - 1), QPoint(omnibox->width() - 1, omnibox->height() - 1)})
      DESIGN(px(image, o + corner) == outside, QStringLiteral("side-panel address corner %1,%2 not rounded").arg(corner.x()).arg(corner.y()));
  }

  // Title-drag zone height follows the visible header; resize margin; double-click.
  if (v.state == QLatin1String("rest") && !v.maximized) {
    DESIGN(window.titleDragZoneHeight() == topBar->height(), "title-drag zone height equals the header height");
    DESIGN(window.titleDragZoneHeight() == (classic ? 40 : 28),
           QStringLiteral("title-drag zone %1 for this mode").arg(window.titleDragZoneHeight()));
    const Qt::Edges top = windowResizeEdges(window.size(), QPoint(window.width() / 2, 5), Qt::WindowNoState);
    DESIGN(top == Qt::Edges(Qt::TopEdge), "6px resize margin at the top");
    DESIGN(windowResizeEdges(window.size(), QPoint(window.width() / 2, 7), Qt::WindowNoState) == Qt::Edges(),
           "no resize edge just inside the margin");
  }

  // Caption hover/pressed shape: centred 28x28 rounded square (radius 8) in the cell.
  if (v.state.startsWith(QLatin1String("hover")) && v.state != QLatin1String("hover") && classic) {
    QWidget *target = v.state == QLatin1String("hovermin") ? minB : v.state == QLatin1String("hovermax") ? maxB : closeB;
    const QPoint o = inWindow(target, &window);
    const int cx = (target->width() - 28) / 2, cy = (target->height() - 28) / 2;
    const QColor outside = px(image, o + QPoint(cx - 2, cy + 14));
    DESIGN(px(image, o + QPoint(cx + 1, cy + 1)) == outside, "caption hover corner not rounded");
    DESIGN(px(image, o + QPoint(cx + 3, cy + 3)) != outside, "caption hover shape reaches radius 8");
    DESIGN(px(image, o + QPoint(cx + 1, cy + 14)) != outside && px(image, o + QPoint(cx + 26, cy + 14)) != outside,
           "caption hover shape is 28px wide");
    DESIGN(px(image, o + QPoint(cx + 14, cy - 2)) == outside, "caption hover shape is 28px high");
  }

  // Side panel: header and sidebar are one surface; shared button states.
  if (!classic && v.state == QLatin1String("rest") && !v.maximized) {
    QWidget *panel = child(&window, "browserSidePanel");
    if (panel && panel->isVisible()) {
      const QPoint pp = inWindow(panel, &window);
      const QColor sidebar = px(image, pp + QPoint(panel->width() / 2, panel->height() * 6 / 10));
      const QColor header = px(image, QPoint(window.width() / 2, 4));
      DESIGN(header == sidebar, QStringLiteral("side-panel header %1 != sidebar surface %2").arg(header.name(), sidebar.name()));
    } else {
      DESIGN(false, "side panel visible in side-panel mode");
    }
    for (const char *name : {"reloadBtn", "pulse-toolbar-button", "passwordsButton", "mediaDownloadButton"}) {
      auto *button = window.findChild<QToolButton *>(QString::fromLatin1(name));
      if (!button || !button->isVisible()) { DESIGN(false, QStringLiteral("side-panel button %1 visible").arg(QString::fromLatin1(name))); continue; }
      DESIGN(button->width() == 30 && button->height() == 30, QStringLiteral("%1 side-panel size").arg(QString::fromLatin1(name)));
      for (const char *mode : {"hover", "pressed"}) {
        if (QLatin1String(mode) == QLatin1String("hover")) button->setAttribute(Qt::WA_UnderMouse, true);
        else button->setDown(true);
        button->update();
        settle(10);
        const QImage shot = window.grab().toImage();
        button->setAttribute(Qt::WA_UnderMouse, false);
        button->setDown(false);
        const QPoint o = inWindow(button, &window);
        const QColor outside = px(shot, o + QPoint(-1, -1));
        const QString what = QStringLiteral("%1 %2").arg(QString::fromLatin1(name), QString::fromLatin1(mode));
        DESIGN(px(shot, o + QPoint(1, 1)) == outside, what + QStringLiteral(" corner not rounded"));
        DESIGN(px(shot, o + QPoint(3, 3)) != outside, what + QStringLiteral(" is not a rounded square (radius 8)"));
        DESIGN(px(shot, o + QPoint(15, 1)) != outside, what + QStringLiteral(" top edge"));
      }
      settle(10);
    }
  }

  // Enabled icons have clearly higher contrast than disabled ones.
  if (classic && v.state == QLatin1String("rest") && !v.maximized) {
    double minEnabled = 1000, maxDisabled = 0;
    QString weakest;
    for (QToolButton *button : navBar->findChildren<QToolButton *>(QString(), Qt::FindDirectChildrenOnly)) {
      if (!button->isVisible() || button->objectName() == QLatin1String("mediaDownloadButton")) continue;
      const QPoint o = inWindow(button, &window);
      const double c = bestContrast(image, QRect(o + QPoint(4, 4), QSize(button->width() - 8, button->height() - 8)), toolbar);
      std::cout << "contrast " << g_context.toStdString() << ' ' << button->objectName().toStdString() << ' '
                << (button->isEnabled() ? "enabled " : "disabled ") << c << '\n';
      if (button->isEnabled()) { if (c < minEnabled) { minEnabled = c; weakest = button->objectName(); } }
      else maxDisabled = std::max(maxDisabled, c);
    }
    DESIGN(minEnabled >= 3.0, QStringLiteral("weakest enabled icon %1 contrast %2").arg(weakest).arg(minEnabled));
    DESIGN(maxDisabled == 0 || minEnabled >= maxDisabled * 1.3,
           QStringLiteral("enabled icons (min %1, %2) not clearly stronger than disabled (max %3)").arg(minEnabled).arg(weakest).arg(maxDisabled));
  }

  // "+" is always fully visible and clickable, with many tabs too.
  if (manyTabs && classic) {
    auto *strip = window.tabStrip();
    const QRect plus = strip->layoutModel().computeNewTabButtonRect(strip->visualTabsRight(), strip->size());
    DESIGN(plus.left() >= 0 && plus.right() < strip->width() && plus.top() >= 0 && plus.bottom() < strip->height(),
           QStringLiteral("+ button %1,%2 %3x%4 inside strip width %5").arg(plus.x()).arg(plus.y()).arg(plus.width()).arg(plus.height()).arg(strip->width()));
    DESIGN(strip->tabAreaRight() <= plus.left(), "tabs end before the + button");
    for (int i = 0; i < 40; ++i) {
      const QRect tab = strip->tabRect(i);
      if (tab.isEmpty()) break;
      const QRect shown = tab.intersected(QRect(0, 0, strip->tabAreaRight(), strip->height()));
      DESIGN(!shown.intersects(plus), QStringLiteral("visible part of tab %1 overlaps +").arg(i));
    }
    const QRect plusWin = plus.translated(inWindow(strip, &window));
    for (QWidget *cell : {minB, maxB, closeB})
      DESIGN(!plusWin.intersects(QRect(inWindow(cell, &window), cell->size())), "+ does not overlap a caption cell");
    int plusClicks = 0;
    const QMetaObject::Connection plusConn = QObject::connect(strip, &dalinira::desktop_tabs::TabStripWidget::newTabRequested, &window, [&] { ++plusClicks; });
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(plus.center()), QPointF(strip->mapToGlobal(plus.center())),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(strip, &press);
    QObject::disconnect(plusConn);
    DESIGN(plusClicks == 1, "clicking + requests a new tab");
  }

  // The progress indicator never moves the page area.
  if (v.state == QLatin1String("rest") && progress) {
    const QRect before(inWindow(page, &window), page->size());
    progress->setValue(40);
    progress->show();
    settle(20);
    const QRect shown(inWindow(page, &window), page->size());
    progress->hide();
    settle(20);
    const QRect after(inWindow(page, &window), page->size());
    DESIGN(before == shown && before == after, "page-area geometry changes with progress visibility");
    checkProgressLine(window, QStringLiteral("progress line"));
    progress->setValue(40);
    progress->show();
    settle(20);
    checkProgressLine(window, QStringLiteral("progress line (shown)"));
    progress->hide();
  }
  window.close();
  settle();
  return true;
}

// Close-button presses: only a painted close button closes the tab.
void runCloseClickCases(AppearanceTheme theme, int dpr) {
  struct Case { const char *name; int tabs; int index; bool hoverFirst; bool expectClose; };
  const Case cases[] = {
      {"narrow-inactive-not-hovered", 14, 6, false, false},
      {"narrow-inactive-hovered", 14, 6, true, true},
      {"wide-inactive", 4, 3, false, true},
      {"active", 14, 2, false, true},
  };
  for (const Case &c : cases) {
    g_context = QStringLiteral("close-click-%1-%2-%3x").arg(QString::fromLatin1(c.name), theme == AppearanceTheme::Dark ? "dark" : "light").arg(dpr);
    QSettings().clear();
    dalinira::layout::setPersistedAppearanceTheme(theme);
    dalinira::layout::applyApplicationTheme(qobject_cast<QApplication *>(QCoreApplication::instance()), theme);
    dalinira::layout::setPersistedLayoutMode(BrowserLayoutMode::Classic);
    QTemporaryDir dir;
    BrowserProfileService profile(dir.path(), nullptr);
    TabManager tabs;
    BrowserServices services;
    services.profileService = &profile;
    services.tabManager = &tabs;
    BrowserWindow window(services);
    for (int i = 0; i < c.tabs; ++i)
      window.addNewTab(QUrl(QStringLiteral("https://example.org/%1").arg(i)), -1, false, QStringLiteral("Page number %1").arg(i + 1));
    window.tabStrip()->setCurrentIndex(2);
    window.resize(1280, 800);
    window.show();
    settle(100);
    auto *strip = window.tabStrip();
    const QRect tab = strip->tabRect(c.index);
    const auto &m = strip->layoutModel().metrics();
    const QPoint closePoint(tab.right() - m.closeButtonTrailingPadding - m.closeButtonSize / 2, tab.center().y());
    const bool narrow = tab.width() < 140;
    DESIGN(narrow == (c.tabs > 10), QStringLiteral("tab width %1 matches the scenario").arg(tab.width()));
    int closed = 0;
    const QMetaObject::Connection closeConn = QObject::connect(strip, &dalinira::desktop_tabs::TabStripWidget::tabCloseRequested, &window, [&](int) { ++closed; });
    if (c.hoverFirst) {
      QMouseEvent move(QEvent::MouseMove, QPointF(closePoint), QPointF(strip->mapToGlobal(closePoint)), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(strip, &move);
      settle(20);
    }
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(closePoint), QPointF(strip->mapToGlobal(closePoint)),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(strip, &press);
    QObject::disconnect(closeConn);
    DESIGN((closed == 1) == c.expectClose, QStringLiteral("press on the close area closed=%1 expected=%2").arg(closed).arg(c.expectClose));
    if (!c.expectClose) DESIGN(strip->currentIndex() == c.index, "press without a painted close button selects the tab");
    window.close();
    settle();
  }
}

// Double-click in empty header space maximizes and restores, in both modes.
void runDoubleClickCases(AppearanceTheme theme) {
  for (BrowserLayoutMode mode : {BrowserLayoutMode::Classic, BrowserLayoutMode::VerticalTabsLeft}) {
    g_context = QStringLiteral("double-click-%1").arg(mode == BrowserLayoutMode::Classic ? "classic" : "sidepanel");
    QSettings().clear();
    dalinira::layout::setPersistedAppearanceTheme(theme);
    dalinira::layout::applyApplicationTheme(qobject_cast<QApplication *>(QCoreApplication::instance()), theme);
    dalinira::layout::setPersistedLayoutMode(mode);
    QTemporaryDir dir;
    BrowserProfileService profile(dir.path(), nullptr);
    TabManager tabs;
    BrowserServices services;
    services.profileService = &profile;
    services.tabManager = &tabs;
    BrowserWindow window(services);
    for (int i = 0; i < 2; ++i)
      window.addNewTab(QUrl(QStringLiteral("https://example.org/%1").arg(i)), -1, false, QStringLiteral("Page %1").arg(i + 1));
    window.resize(1280, 800);
    window.show();
    settle(100);
    const QPoint spot(900, 8);  // empty strip (classic) or empty header (side panel)
    QWidget *target = window.childAt(spot);
    if (!target) { DESIGN(false, "a widget under the header spot"); continue; }
    const QPoint local = target->mapFrom(&window, spot);
    const auto dbl = [&] {
      QMouseEvent ev(QEvent::MouseButtonDblClick, QPointF(local), QPointF(target->mapToGlobal(local)), Qt::LeftButton,
                     Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(target, &ev);
      settle(80);
    };
    DESIGN(!window.isMaximized(), "starts normal");
    dbl();
    DESIGN(window.isMaximized(), "double-click on the empty header maximizes");
    dbl();
    DESIGN(!window.isMaximized(), "second double-click restores");
    window.close();
    settle();
  }
}

// classic -> side panel -> classic keeps the toolbar and the load line intact.
void runRoundTrip(AppearanceTheme theme) {
  g_context = QStringLiteral("round-trip-%1").arg(theme == AppearanceTheme::Dark ? "dark" : "light");
  QSettings().clear();
  dalinira::layout::setPersistedAppearanceTheme(theme);
  dalinira::layout::applyApplicationTheme(qobject_cast<QApplication *>(QCoreApplication::instance()), theme);
  dalinira::layout::setPersistedLayoutMode(BrowserLayoutMode::Classic);
  QTemporaryDir dir;
  BrowserProfileService profile(dir.path(), nullptr);
  TabManager tabs;
  BrowserServices services;
  services.profileService = &profile;
  services.tabManager = &tabs;
  BrowserWindow window(services);
  for (int i = 0; i < 5; ++i)
    window.addNewTab(QUrl(QStringLiteral("https://example.org/%1").arg(i)), -1, false, QStringLiteral("Page %1").arg(i + 1));
  window.resize(1280, 800);
  window.show();
  settle(100);
  checkToolbarOrder(window, QStringLiteral("classic"));
  checkProgressLine(window, QStringLiteral("classic"));
  window.applyLayoutMode(BrowserLayoutMode::VerticalTabsLeft);
  settle(500);
  checkProgressLine(window, QStringLiteral("side panel"));
  window.applyLayoutMode(BrowserLayoutMode::Classic);
  settle(500);
  checkToolbarOrder(window, QStringLiteral("after round trip"));
  checkProgressLine(window, QStringLiteral("after round trip"));
  // Full screen hides the chrome rows (offscreen QPA does not run the real
  // full-screen path, so hide them as it does): the line is parked off-screen.
  QWidget *topBar = child(&window, "topBar"), *navBar = child(&window, "navBar");
  auto *bar = window.findChild<QProgressBar *>(QStringLiteral("loadProgressBar"));
  QWidget *body = child(&window, "bodyContainer");
  if (topBar && navBar && bar && body) {
    QWidget *bookmarks = child(&window, "bookmark-bar");
    const bool bookmarksWereVisible = bookmarks && bookmarks->isVisible();
    topBar->hide(); navBar->hide();
    if (bookmarks) bookmarks->hide();
    settle(100);
    DESIGN(inWindow(body, &window).y() == 0 && inWindow(bar, &window).y() + bar->height() <= 0,
           QStringLiteral("progress line parked off-screen without chrome (bar y %1, body y %2)").arg(inWindow(bar, &window).y()).arg(inWindow(body, &window).y()));
    topBar->show(); navBar->show();
    if (bookmarks && bookmarksWereVisible) bookmarks->show();
    settle(100);
    checkProgressLine(window, QStringLiteral("chrome shown again"));
  } else {
    DESIGN(false, "chrome widgets for the parked-line check");
  }
  window.showNormal();
  settle(100);
  window.close();
  settle();
}

// ---- Tab overflow: the active tab is always visible -----------------------
struct OverflowWindow {
  QTemporaryDir dir;
  std::unique_ptr<BrowserProfileService> profile;
  TabManager tabs;
  BrowserServices services;
  std::unique_ptr<BrowserWindow> window;
};

std::unique_ptr<OverflowWindow> makeOverflowWindow(AppearanceTheme theme, int tabCount, int pinned, int width) {
  auto w = std::make_unique<OverflowWindow>();
  QSettings().clear();
  dalinira::layout::setPersistedAppearanceTheme(theme);
  dalinira::layout::applyApplicationTheme(qobject_cast<QApplication *>(QCoreApplication::instance()), theme);
  dalinira::layout::setPersistedLayoutMode(BrowserLayoutMode::Classic);
  w->profile = std::make_unique<BrowserProfileService>(w->dir.path(), nullptr);
  w->services.profileService = w->profile.get();
  w->services.tabManager = &w->tabs;
  w->window = std::make_unique<BrowserWindow>(w->services);
  for (int i = 0; i < tabCount; ++i)
    w->window->addNewTab(QUrl(QStringLiteral("https://example.org/%1").arg(i)), -1, i < pinned,
                         QStringLiteral("Overflow tab number %1").arg(i + 1));
  w->window->resize(width, 800);
  w->window->show();
  settle(350);
  return w;
}

// The active tab (including its close button) lies inside the visible tab
// area: right of the pinned tabs, left of the "+" and clear of the caption cells.
void checkActiveVisible(BrowserWindow &window, const QString &label) {
  auto *strip = window.tabStrip();
  const int active = strip->currentIndex();
  if (active < 0) { DESIGN(false, label + QStringLiteral(": an active tab")); return; }
  const QRect r = strip->tabRect(active);
  const bool pinned = strip->isTabPinned(active);
  const int left = pinned ? 0 : strip->pinnedAreaRight();
  const QRect plus = strip->layoutModel().computeNewTabButtonRect(strip->visualTabsRight(), strip->size());
  DESIGN(r.left() >= left && r.right() < strip->tabAreaRight(),
         QStringLiteral("%1: active tab %2 rect %3..%4 outside [%5,%6)").arg(label).arg(active).arg(r.left()).arg(r.right()).arg(left).arg(strip->tabAreaRight()));
  DESIGN(r.right() < plus.left(), label + QStringLiteral(": active tab clear of the + button"));
  const QRect inWin = r.translated(inWindow(strip, &window));
  for (const char *name : {"captionMinimize", "captionMaximize", "captionClose"}) {
    QWidget *cell = child(&window, name);
    if (cell) DESIGN(!inWin.intersects(QRect(inWindow(cell, &window), cell->size())), label + QStringLiteral(": active tab clear of caption cells"));
  }
  const auto &m = strip->layoutModel().metrics();
  if (!pinned) {
    const int closeLeft = r.right() - m.closeButtonTrailingPadding - m.closeButtonSize;
    DESIGN(closeLeft >= left && r.right() < strip->tabAreaRight(), label + QStringLiteral(": active close button visible"));
  }
  DESIGN(strip->scrollOffset() >= 0 && strip->scrollOffset() <= strip->maxScrollOffset(), label + QStringLiteral(": offset in range"));
}

void saveOverflowShot(BrowserWindow &window, const QString &name, int dpr) {
  const QImage image = window.grab().toImage();
  QDir().mkpath(g_outDir);
  const int topH = int(140 * image.devicePixelRatio());
  const bool ok = image.copy(0, 0, image.width(), qMin(topH, image.height()))
                      .save(g_outDir + QLatin1Char('/') + name + QStringLiteral("-%1x-top.png").arg(dpr));
  SANITY(ok, "overflow PNG saved");
}

void wheel(QWidget *target, QPoint angle, QPoint pixel = QPoint()) {
  QWheelEvent ev(QPointF(target->width() / 2, target->height() / 2), QPointF(target->mapToGlobal(QPoint(target->width() / 2, target->height() / 2))),
                 pixel, angle, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
  QApplication::sendEvent(target, &ev);
  settle(20);
}

// Pixels differing between two grabs inside a window-coordinate rect.
bool regionsDiffer(const QImage &a, const QImage &b, const QRect &rect) {
  for (int y = rect.top(); y <= rect.bottom(); ++y)
    for (int x = rect.left(); x <= rect.right(); ++x)
      if (px(a, QPoint(x, y)) != px(b, QPoint(x, y))) return true;
  return false;
}

void runOverflowCases(AppearanceTheme theme, int dpr) {
  const QString themeName = theme == AppearanceTheme::Dark ? QStringLiteral("dark") : QStringLiteral("light");
  // 30 and 60 tabs at 1280 and 900, without and with 3 pinned tabs.
  for (int tabCount : {30, 60}) {
    for (int width : {1280, 900}) {
      for (int pinned : {0, 3}) {
        auto holder = makeOverflowWindow(theme, tabCount, pinned, width);
        BrowserWindow &window = *holder->window;
        auto *strip = window.tabStrip();
        const QString label = QStringLiteral("overflow-%1-%2t-%3p-%4").arg(themeName).arg(tabCount).arg(pinned).arg(width);
        g_context = label + QStringLiteral("-%1x").arg(dpr);
        DESIGN(strip->isOverflowing(), "the strip overflows");
        const auto activate = [&](const QString &step, const std::function<void()> &action) {
          action();
          settle(60);
          checkActiveVisible(window, g_context + QLatin1Char(' ') + step);
        };
        activate(QStringLiteral("first (API)"), [&] { strip->setCurrentIndex(pinned); });
        if (pinned == 0 || width == 1280) saveOverflowShot(window, label + QStringLiteral("-first"), dpr);
        activate(QStringLiteral("middle (API)"), [&] { strip->setCurrentIndex(tabCount / 2); });
        saveOverflowShot(window, label + QStringLiteral("-middle"), dpr);
        activate(QStringLiteral("last (API)"), [&] { strip->setCurrentIndex(tabCount - 1); });
        saveOverflowShot(window, label + QStringLiteral("-last"), dpr);
        activate(QStringLiteral("next wraps to first (keyboard action)"), [&] { window.triggerBrowserAction(QStringLiteral("tabs.next")); });
        activate(QStringLiteral("previous wraps to last (keyboard action)"), [&] { window.triggerBrowserAction(QStringLiteral("tabs.previous")); });
        activate(QStringLiteral("select last (keyboard action)"), [&] { window.triggerBrowserAction(QStringLiteral("tabs.select_last")); });
        for (int i = 0; i < 4; ++i)
          activate(QStringLiteral("previous x%1").arg(i + 1), [&] { window.triggerBrowserAction(QStringLiteral("tabs.previous")); });
        window.close();
        settle();
      }
    }
  }

  // Behaviour on one 30-tab window with 3 pinned tabs.
  {
    auto holder = makeOverflowWindow(theme, 30, 3, 1280);
    BrowserWindow &window = *holder->window;
    auto *strip = window.tabStrip();
    g_context = QStringLiteral("overflow-behaviour-%1-%2x").arg(themeName).arg(dpr);
    const int pinnedRight = strip->pinnedAreaRight();
    DESIGN(pinnedRight == 3 * strip->layoutModel().metrics().pinnedTabWidth, "pinned tabs keep their width");

    // Wheel scrolls the overflowing strip and does not change the active tab.
    strip->setCurrentIndex(3);
    settle(60);
    const int active = strip->currentIndex();
    const int pinnedRectBefore = strip->tabRect(0).x();
    const int offset0 = strip->scrollOffset();
    wheel(strip, QPoint(0, -120));
    DESIGN(strip->scrollOffset() == offset0 + strip->layoutModel().metrics().minTabWidth, QStringLiteral("wheel down scrolls right (%1 -> %2)").arg(offset0).arg(strip->scrollOffset()));
    DESIGN(strip->currentIndex() == active, "wheel does not change the active tab while overflowing");
    DESIGN(strip->tabRect(0).x() == pinnedRectBefore, "pinned tabs stay fixed while scrolling");
    wheel(strip, QPoint(0, 120));
    DESIGN(strip->scrollOffset() == offset0, "wheel up scrolls back");
    wheel(strip, QPoint(), QPoint(-40, 0));
    DESIGN(strip->scrollOffset() == offset0 + 40, "horizontal trackpad delta scrolls");
    wheel(strip, QPoint(120, 0));
    DESIGN(strip->scrollOffset() < offset0 + 40, "horizontal wheel scrolls left");
    wheel(strip, QPoint(0, 120 * 1000));
    DESIGN(strip->scrollOffset() == 0, "scroll clamps at the start");
    wheel(strip, QPoint(0, -120 * 1000));
    DESIGN(strip->scrollOffset() == strip->maxScrollOffset(), "scroll clamps at the end");

    // Re-selecting the same active tab must reveal it after a manual scroll,
    // without emitting a spurious selection change.
    int selectionChanges = 0;
    const auto selectionWatch = QObject::connect(strip, &dalinira::desktop_tabs::TabStripWidget::currentChanged,
        strip, [&](int) { ++selectionChanges; });
    strip->setCurrentIndex(active);
    settle(60);
    checkActiveVisible(window, QStringLiteral("same active tab reselected after wheel scroll"));
    DESIGN(selectionChanges == 0, "revealing the same tab does not change selection");
    QObject::disconnect(selectionWatch);
    wheel(strip, QPoint(0, -120 * 1000));

    // Hidden tabs are not hit-testable.
    DESIGN(strip->tabAt(QPoint(strip->tabAreaRight() + 2, 20)) == -1, "no tab beyond the tab area");
    const int underPinned = strip->tabAt(QPoint(pinnedRight / 2, 20));
    DESIGN(underPinned >= 0 && underPinned < 3, "under the pinned area only pinned tabs are hit");
    const QRect first = strip->tabRect(3);
    DESIGN(first.right() < pinnedRight || first.left() < 0 || strip->visibleTabRect(3).isEmpty(), "first unpinned tab is scrolled out");
    DESIGN(strip->visibleTabRect(3).isEmpty(), "scrolled-out tab has an empty visible rect");

    // A press on a partially visible tab selects it and shows it fully.
    wheel(strip, QPoint(0, 120 * 1000));  // back to the start; the active tab (3) stays selected
    DESIGN(strip->scrollOffset() == 0 && strip->currentIndex() == 3, "scrolled back to the start with tab 3 active");
    settle(60);
    int partial = -1;
    const auto findPartial = [&] {
      for (int i = 4; i < strip->count(); ++i) {
        const QRect r = strip->tabRect(i);
        if (r.left() < strip->tabAreaRight() - 10 && r.right() >= strip->tabAreaRight()) return i;
      }
      return -1;
    };
    partial = findPartial();
    if (partial < 0) {  // tab boundaries happen to align with the edge: nudge the offset
      strip->scrollBy(50);
      settle(60);
      partial = findPartial();
    }
    {
      QString dbg = QStringLiteral("areaRight %1 offset %2 max %3 rects").arg(strip->tabAreaRight()).arg(strip->scrollOffset()).arg(strip->maxScrollOffset());
      for (int i = 3; i < 14; ++i) dbg += QStringLiteral(" [%1:%2..%3]").arg(i).arg(strip->tabRect(i).left()).arg(strip->tabRect(i).right());
      DESIGN(partial > 0, QStringLiteral("a partially visible tab exists at the right edge: ") + dbg);
    }
    if (partial > 0) {
      const QRect r = strip->tabRect(partial);
      const QPoint at((r.left() + strip->tabAreaRight()) / 2, 20);
      QMouseEvent press(QEvent::MouseButtonPress, QPointF(at), QPointF(strip->mapToGlobal(at)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
      QApplication::sendEvent(strip, &press);
      QMouseEvent release(QEvent::MouseButtonRelease, QPointF(at), QPointF(strip->mapToGlobal(at)), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
      QApplication::sendEvent(strip, &release);
      settle(60);
      DESIGN(strip->currentIndex() == partial, QStringLiteral("press on the partially visible tab %1 selects it (active %2)").arg(partial).arg(strip->currentIndex()));
      checkActiveVisible(window, QStringLiteral("after pressing a partially visible tab"));
    }

    // Resize smaller and larger re-reveals.
    strip->setCurrentIndex(20);
    settle(60);
    window.resize(900, 800);
    settle(200);
    checkActiveVisible(window, QStringLiteral("after shrinking the window"));
    wheel(strip, QPoint(0, 120 * 1000));  // scroll away from the active tab
    window.resize(1280, 800);
    settle(200);
    checkActiveVisible(window, QStringLiteral("after enlarging the window"));

    // Closing the active last tab keeps a visible active tab and a valid offset.
    strip->setCurrentIndex(29);
    settle(60);
    window.triggerBrowserAction(QStringLiteral("tabs.close"));
    settle(450);
    DESIGN(strip->count() == 29, QStringLiteral("active tab closed (%1 tabs)").arg(strip->count()));
    checkActiveVisible(window, QStringLiteral("after closing the active last tab"));

    // Closing a hidden, non-active tab re-clamps the offset.
    strip->setCurrentIndex(3);
    settle(60);
    for (int i = 0; i < 6; ++i) {
      window.closeTab(strip->count() - 1);
      settle(450);
    }
    DESIGN(strip->scrollOffset() <= strip->maxScrollOffset(), QStringLiteral("closing hidden tabs re-clamps the offset (%1 > max %2)").arg(strip->scrollOffset()).arg(strip->maxScrollOffset()));
    // (Closing any tab makes the browser activate min(index, last): the new last tab, which must then be revealed.)
    DESIGN(strip->currentIndex() == strip->count() - 1, QStringLiteral("browser activates the new last tab (active %1, %2 tabs)").arg(strip->currentIndex()).arg(strip->count()));
    checkActiveVisible(window, QStringLiteral("after closing hidden tabs"));

    // Pinning and unpinning keep the active tab visible.
    strip->setCurrentIndex(15);
    settle(60);
    strip->setTabPinned(3, true);
    settle(300);
    checkActiveVisible(window, QStringLiteral("after pinning a tab"));
    strip->setTabPinned(3, false);
    settle(300);
    checkActiveVisible(window, QStringLiteral("after unpinning a tab"));
    window.close();
    settle();
  }

  // Nothing overflows: the wheel still cycles tabs and the offset stays 0.
  {
    auto holder = makeOverflowWindow(theme, 4, 0, 1280);
    BrowserWindow &window = *holder->window;
    auto *strip = window.tabStrip();
    g_context = QStringLiteral("no-overflow-wheel-%1-%2x").arg(themeName).arg(dpr);
    DESIGN(!strip->isOverflowing() && strip->scrollOffset() == 0, "four tabs do not overflow");
    strip->setCurrentIndex(0);
    settle(60);
    wheel(strip, QPoint(0, -120));
    DESIGN(strip->currentIndex() == 1, "wheel still cycles to the next tab without overflow");
    DESIGN(strip->scrollOffset() == 0, "no scrolling without overflow");
    window.close();
    settle();
  }

  // Edge fades only on the sides with hidden tabs (pixel diff with fades off).
  {
    auto holder = makeOverflowWindow(theme, 30, 0, 1280);
    BrowserWindow &window = *holder->window;
    auto *strip = window.tabStrip();
    g_context = QStringLiteral("edge-fades-%1-%2x").arg(themeName).arg(dpr);
    const QPoint origin = inWindow(strip, &window);
    const QRect leftRegion(origin.x() + strip->pinnedAreaRight(), origin.y(), 16, strip->height());
    const QRect rightRegion(origin.x() + strip->tabAreaRight() - 16, origin.y(), 16, strip->height());
    const QRect middleRegion(origin.x() + strip->pinnedAreaRight() + 16, origin.y(),
                             strip->tabAreaRight() - strip->pinnedAreaRight() - 32, strip->height());
    for (int step = 0; step < 3; ++step) {
      strip->setCurrentIndex(step == 0 ? 0 : step == 1 ? 14 : 29);
      if (step == 1) strip->scrollBy(-60);  // somewhere inside: hidden tabs on both sides
      settle(80);
      const bool hiddenLeft = strip->scrollOffset() > 0;
      const bool hiddenRight = strip->scrollOffset() < strip->maxScrollOffset();
      const QImage with = window.grab().toImage();
      strip->setProperty("edgeFades", false);
      strip->update();
      settle(40);
      const QImage without = window.grab().toImage();
      strip->setProperty("edgeFades", QVariant());
      strip->update();
      settle(40);
      DESIGN(regionsDiffer(with, without, leftRegion) == hiddenLeft, QStringLiteral("left fade %1 at step %2 (offset %3)").arg(hiddenLeft ? "expected" : "absent").arg(step).arg(strip->scrollOffset()));
      DESIGN(regionsDiffer(with, without, rightRegion) == hiddenRight, QStringLiteral("right fade %1 at step %2 (offset %3)").arg(hiddenRight ? "expected" : "absent").arg(step).arg(strip->scrollOffset()));
      DESIGN(!regionsDiffer(with, without, middleRegion), QStringLiteral("fades stay at the edges (step %1)").arg(step));
    }
    window.close();
    settle();
  }
}

// ---- Drag end, popup anchors, pinned separator -------------------------------
// Real drag sessions are driven through TabDragController's entry points
// (handleMousePress / handleMouseMove / handleMouseRelease / handleCancel), the
// same calls the GUI-gated tab tests use: offscreen QPA cannot synthesize
// window-system pointer input, so no QWindow-level mouse events are involved.
void checkStripInvariants(BrowserWindow &window, const QString &label) {
  auto *strip = window.tabStrip();
  DESIGN(strip->scrollOffset() >= 0 && strip->scrollOffset() <= strip->maxScrollOffset(),
         QStringLiteral("%1: offset %2 within [0,%3]").arg(label).arg(strip->scrollOffset()).arg(strip->maxScrollOffset()));
  checkActiveVisible(window, label);
  if (strip->isOverflowing() && strip->count() > 0) {
    const QRect last = strip->tabRect(strip->count() - 1);
    DESIGN(last.right() >= strip->tabAreaRight() - 1,
           QStringLiteral("%1: no blank space after the last tab (right %2 < area %3)").arg(label).arg(last.right()).arg(strip->tabAreaRight()));
  }
}

bool beginControllerDrag(BrowserWindow &window, int index, int cursorLocalX) {
  auto *strip = window.tabStrip();
  auto &dc = dalinira::desktop_tabs::TabDragController::instance();
  const QRect r = strip->tabRect(index);
  const QPoint pressLocal = r.center();
  const QPoint pressGlobal = strip->mapToGlobal(pressLocal);
  dc.handleMousePress(&window, strip, index, pressGlobal, pressLocal - r.topLeft(), window.mapFromGlobal(pressGlobal));
  dc.handleMouseMove(strip->mapToGlobal(QPoint(cursorLocalX, pressLocal.y())));
  settle(30);
  return dc.isActive();
}

void runDragEndCases(AppearanceTheme theme, int dpr) {
  const QString themeName = theme == AppearanceTheme::Dark ? QStringLiteral("dark") : QStringLiteral("light");
  auto &dc = dalinira::desktop_tabs::TabDragController::instance();

  // (a) Another tab is closed during the drag; the drop ends consistent.
  {
    auto holder = makeOverflowWindow(theme, 30, 3, 1280);
    BrowserWindow &window = *holder->window;
    auto *strip = window.tabStrip();
    g_context = QStringLiteral("drag-close-%1-%2x").arg(themeName).arg(dpr);
    strip->setCurrentIndex(15);
    settle(60);
    const int offsetBefore = strip->scrollOffset();
    const QRect r = strip->tabRect(15);
    DESIGN(beginControllerDrag(window, 15, r.center().x() + 30), "a drag session started");
    DESIGN(strip->scrollOffset() == offsetBefore, "offset frozen when the drag starts");
    window.closeTab(strip->count() - 1);
    settle(450);
    DESIGN(strip->scrollOffset() >= 0 && strip->scrollOffset() <= strip->maxScrollOffset(), "offset valid after a tab closed during the drag");
    dc.handleMouseRelease(strip->mapToGlobal(QPoint(r.center().x() + 30, r.center().y())));
    settle(500);
    DESIGN(!dc.isActive(), "drag finished");
    DESIGN(strip->count() == 29, QStringLiteral("a tab closed during the drag (%1 tabs)").arg(strip->count()));
    checkStripInvariants(window, QStringLiteral("after the drop"));
    window.close();
    settle();
  }

  // (b) Drop onto a partially visible slot at the right edge, then (d) a 1px resize keeps the offset.
  {
    auto holder = makeOverflowWindow(theme, 30, 3, 1280);
    BrowserWindow &window = *holder->window;
    auto *strip = window.tabStrip();
    g_context = QStringLiteral("drag-edge-drop-%1-%2x").arg(themeName).arg(dpr);
    strip->setCurrentIndex(4);
    settle(60);
    int partial = -1;
    const auto findPartial = [&] {
      for (int i = 5; i < strip->count(); ++i) {
        const QRect t = strip->tabRect(i);
        if (t.left() < strip->tabAreaRight() - 20 && t.right() >= strip->tabAreaRight()) return i;
      }
      return -1;
    };
    partial = findPartial();
    if (partial < 0) { strip->scrollBy(50); settle(60); partial = findPartial(); }
    DESIGN(partial > 0, "a partially visible slot at the right edge");
    if (partial > 0) {
      const QRect t = strip->tabRect(partial);
      const int target = (t.left() + strip->tabAreaRight()) / 2;
      DESIGN(beginControllerDrag(window, 4, strip->tabRect(4).center().x() + 30), "a drag session started");
      const QRect dragged = strip->tabRect(4);
      dc.handleMouseMove(strip->mapToGlobal(QPoint(target, dragged.center().y())));
      settle(30);
      dc.handleMouseRelease(strip->mapToGlobal(QPoint(target, dragged.center().y())));
      settle(600);
      DESIGN(!dc.isActive(), "drag finished");
      int movedTo = -1;
      for (int i = 0; i < strip->count(); ++i)
        if (strip->tabText(i) == QStringLiteral("Overflow tab number 5")) movedTo = i;
      DESIGN(movedTo >= partial - 1 && strip->currentIndex() == movedTo,
             QStringLiteral("tab dropped at the edge slot (now index %1, active %2, edge tab %3, target x %4, areaRight %5)")
                 .arg(movedTo).arg(strip->currentIndex()).arg(partial).arg(target).arg(strip->tabAreaRight()));
      checkStripInvariants(window, QStringLiteral("after the edge drop"));

      // (d) A later unrelated relayout does not make the offset jump.
      const int before = strip->scrollOffset();
      window.resize(window.width() + 1, window.height());
      settle(200);
      DESIGN(std::abs(strip->scrollOffset() - before) <= 1, QStringLiteral("1px resize keeps the offset (%1 -> %2)").arg(before).arg(strip->scrollOffset()));
      checkStripInvariants(window, QStringLiteral("after a 1px resize"));
    }
    window.close();
    settle();
  }

  // (c) Cancel (controller) and Escape (strip) leave order and invariants intact.
  {
    auto holder = makeOverflowWindow(theme, 30, 3, 1280);
    BrowserWindow &window = *holder->window;
    auto *strip = window.tabStrip();
    g_context = QStringLiteral("drag-cancel-%1-%2x").arg(themeName).arg(dpr);
    strip->setCurrentIndex(15);
    settle(60);
    QStringList order;
    for (int i = 0; i < strip->count(); ++i) order << strip->tabText(i);
    const QRect r = strip->tabRect(15);
    DESIGN(beginControllerDrag(window, 15, r.center().x() + 120), "a drag session started");
    dc.handleCancel();
    settle(400);
    DESIGN(!dc.isActive(), "drag cancelled");
    QStringList after;
    for (int i = 0; i < strip->count(); ++i) after << strip->tabText(i);
    DESIGN(after == order, "cancel keeps the original order");
    DESIGN(strip->currentIndex() == 15, "cancel keeps the active tab");
    checkStripInvariants(window, QStringLiteral("after cancel"));

    // Escape on a strip-level drag, with a resize during it.
    const QRect r2 = strip->tabRect(15);
    strip->controllerBeginDrag(15, strip->mapToGlobal(r2.center()), r2.center() - r2.topLeft());
    window.resize(900, 800);
    settle(200);
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(strip, &esc);
    settle(300);
    after.clear();
    for (int i = 0; i < strip->count(); ++i) after << strip->tabText(i);
    DESIGN(after == order, "Escape keeps the original order");
    checkStripInvariants(window, QStringLiteral("after Escape and a resize during the drag"));
    window.close();
    settle();
  }

  // (e) Group popup anchors inside the visible tab area even when the group's tab is scrolled out.
  {
    auto holder = makeOverflowWindow(theme, 30, 3, 1280);
    BrowserWindow &window = *holder->window;
    auto *strip = window.tabStrip();
    g_context = QStringLiteral("group-anchor-%1-%2x").arg(themeName).arg(dpr);
    strip->setCurrentIndex(20);
    settle(60);
    const uint64_t tabId = strip->tabId(20);
    window.createGroupFromExistingTab(tabId);
    settle(100);
    const auto gid = strip->groupModel() ? strip->groupModel()->groupIdForTab(tabId) : std::nullopt;
    DESIGN(gid.has_value(), "a group was created");
    if (gid.has_value()) {
      for (auto *popup : window.findChildren<dalinira::desktop_tabs::TabGroupPopup *>()) popup->hide();
      wheel(strip, QPoint(0, 120 * 1000));  // scroll the grouped tab out of view
      window.grab();                         // refresh the cached chip rects
      DESIGN(strip->visibleTabRect(20).isEmpty(), "the grouped tab is scrolled out of view");
      const int pinnedRight = strip->pinnedAreaRight();
      const QPoint anchor = strip->mapFromGlobal(strip->groupAnchorGlobalPoint(*gid));
      DESIGN(anchor.x() >= pinnedRight && anchor.x() < strip->tabAreaRight(),
             QStringLiteral("group anchor x %1 inside [%2,%3)").arg(anchor.x()).arg(pinnedRight).arg(strip->tabAreaRight()));
      const QPoint tabAnchor = strip->mapFromGlobal(strip->tabAnchorGlobalPoint(20));
      DESIGN(tabAnchor.x() >= pinnedRight && tabAnchor.x() < strip->tabAreaRight(), "tab anchor inside the visible tab area");
      window.showTabGroupPopup(*gid);
      settle(100);
      bool shown = false;
      for (auto *popup : window.findChildren<dalinira::desktop_tabs::TabGroupPopup *>()) {
        if (!popup->isVisible()) continue;
        shown = true;
        const int x = strip->mapFromGlobal(popup->pos()).x();
        DESIGN(x >= pinnedRight - 1 && x < strip->tabAreaRight(), QStringLiteral("popup at strip x %1 inside the visible tab area").arg(x));
        popup->hide();
      }
      DESIGN(shown, "the group popup is shown");
    }
    window.close();
    settle();
  }

  // (f) A separator marks the pinned boundary only while tabs are scrolled under it.
  {
    auto holder = makeOverflowWindow(theme, 30, 3, 1280);
    BrowserWindow &window = *holder->window;
    auto *strip = window.tabStrip();
    g_context = QStringLiteral("pinned-separator-%1-%2x").arg(themeName).arg(dpr);
    strip->setCurrentIndex(3);
    settle(60);
    strip->scrollBy(300);
    settle(60);
    const QImage image = window.grab().toImage();
    const QPoint origin = inWindow(strip, &window);
    const auto &appearance = dalinira::desktop_tabs::tabAppearance(strip->tabStyle());
    const QColor bg = theme == AppearanceTheme::Dark ? QColor(0x1c, 0x1b, 0x22) : QColor(0xee, 0xf2, 0xf7);
    const QColor sep = appearance.separator;
    const double a = sep.alphaF();
    const QColor expected(int(std::lround(sep.red() * a + bg.red() * (1 - a))), int(std::lround(sep.green() * a + bg.green() * (1 - a))),
                          int(std::lround(sep.blue() * a + bg.blue() * (1 - a))));
    const QColor got = px(image, origin + QPoint(strip->pinnedAreaRight(), appearance.separatorTopInset + 4));
    const auto near = [](int x, int y) { return std::abs(x - y) <= 3; };
    DESIGN(near(got.red(), expected.red()) && near(got.green(), expected.green()) && near(got.blue(), expected.blue()),
           QStringLiteral("pinned separator colour %1 vs expected %2").arg(got.name(), expected.name()));
    saveOverflowShot(window, QStringLiteral("overflow-%1-pinned-separator").arg(themeName), dpr);
    window.close();
    settle();
  }
}

int runChild() {
  const int dpr = qEnvironmentVariableIntValue("QT_SCALE_FACTOR") == 2 ? 2 : 1;
  dalinira::test::ScopedRecordingBackend backend;
  BrowserWindow::installTabDragDelegates();  // the move/transfer delegates main() installs
  const QList<AppearanceTheme> themes{AppearanceTheme::Dark, AppearanceTheme::Light};
  const QList<BrowserLayoutMode> layouts{BrowserLayoutMode::Classic, BrowserLayoutMode::VerticalTabsLeft};
  for (auto theme : themes) {
    for (auto layout : layouts) {
      for (QSize size : {QSize(1280, 800), QSize(900, 600)})
        runVariant({theme, layout, false, size, QStringLiteral("rest")}, dpr);
      runVariant({theme, layout, true, QSize(1280, 800), QStringLiteral("rest")}, dpr);
    }
    for (QSize size : {QSize(1280, 800), QSize(900, 600)})
      for (const char *state : {"manytabs", "manytabs30"})
        runVariant({theme, BrowserLayoutMode::Classic, false, size, QString::fromLatin1(state)}, dpr);
    runCloseClickCases(theme, dpr);
    runRoundTrip(theme);
    runDoubleClickCases(theme);
    runOverflowCases(theme, dpr);
    runDragEndCases(theme, dpr);
    for (const char *state : {"tabhover", "omnifocus", "hovermin", "hovermax", "hoverclose"})
      runVariant({theme, BrowserLayoutMode::Classic, false, QSize(1280, 800), QString::fromLatin1(state)}, dpr);
    runVariant({theme, BrowserLayoutMode::VerticalTabsLeft, false, QSize(1280, 800), QStringLiteral("hoverclose")}, dpr);
  }
  std::cout << (g_failures ? "FAILED " : "PASS ") << "chrome design screenshots dpr=" << dpr
            << " failures=" << g_failures << '\n';
  return g_failures ? 1 : 0;
}
}  // namespace

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  app.setOrganizationName(QStringLiteral("DaliNiraTest"));
  app.setApplicationName(QStringLiteral("ChromeDesign"));
  app.setQuitOnLastWindowClosed(false);
  g_enforce = qEnvironmentVariable("DALINIRA_CHROME_DESIGN_ASSERT") != QLatin1String("0");
  g_outDir = qEnvironmentVariable("DALINIRA_CHROME_DESIGN_OUT", QStringLiteral(DALINIRA_CHROME_DESIGN_DEFAULT_OUT));
  if (app.arguments().contains(QStringLiteral("--child"))) return runChild();
  int rc = 0;
  for (const char *scale : {"1", "2"}) {
    QProcess process;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("QT_SCALE_FACTOR"), QString::fromLatin1(scale));
    // The default offscreen screen is 800x600: use one that is 1280x800 in
    // logical pixels at either scale, so a maximized window is realistic.
    QDir().mkpath(g_outDir);
    const QString config = g_outDir + QStringLiteral("/offscreen-screen-%1x.json").arg(QString::fromLatin1(scale));
    QFile file(config);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      const int factor = QByteArray(scale).toInt();
      file.write(QStringLiteral("{\"screens\":[{\"name\":\"chrome-design\",\"x\":0,\"y\":0,\"width\":%1,\"height\":%2}]}")
                     .arg(1280 * factor).arg(800 * factor).toUtf8());
      file.close();
      env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen:configfile=") + config);
    }
    process.setProcessEnvironment(env);
    process.setProcessChannelMode(QProcess::ForwardedChannels);
    process.start(app.applicationFilePath(), {QStringLiteral("--child")});
    if (!process.waitForFinished(240000) || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
      std::cerr << "child with QT_SCALE_FACTOR=" << scale << " failed\n";
      rc = 1;
    }
  }
  return rc;
}
