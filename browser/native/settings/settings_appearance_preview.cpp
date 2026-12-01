#include "settings_appearance_preview.h"

#include <QPainter>
#include <QPainterPath>
#include <QPixmap>

#include "desktop_tabs/tab_appearance.h"
#include "layout/browser_layout.h"
#include "layout/theme_catalog.h"

namespace dalinira::settings {
namespace {

using dalinira::desktop_tabs::TabStyle;

// Colors of the sketches, for the application's dark or light theme (the
// page's own palette is pinned by its style sheet).
struct Sketch {
  QColor frame, chrome, page, line, strong, accent, strip;
};

Sketch sketch() {
  const bool light = dalinira::layout::applicationUsesLightTheme();
  const QColor accent = dalinira::theme::resolveActiveTheme(light).accent;
  if (light)
    return {QColor("#e6ecf2"), QColor("#ffffff"), QColor("#f6f8fb"), QColor("#cbd5df"), QColor("#9fb0c2"),
            accent, QColor("#eef2f7")};
  return {QColor("#0d1319"), QColor("#1c2733"), QColor("#141d27"), QColor("#2c3a48"), QColor("#4c6074"),
          accent, QColor("#1b1a21")};
}

void roundedBar(QPainter &p, const QRectF &r, const QColor &color) {
  p.setPen(Qt::NoPen);
  p.setBrush(color);
  p.drawRoundedRect(r, r.height() / 2, r.height() / 2);
}

}  // namespace

AppearancePreview::AppearancePreview(TabStyle style, QWidget *parent)
    : QWidget(parent), isTabStyle_(true), style_(style) {
  setAttribute(Qt::WA_TransparentForMouseEvents);  // the card takes the click
  setFixedSize(150, 40);
}

AppearancePreview::AppearancePreview(const QString &layoutId, QWidget *parent)
    : QWidget(parent), layoutId_(layoutId) {
  setAttribute(Qt::WA_TransparentForMouseEvents);
  setFixedSize(104, 64);
}

void AppearancePreview::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);
  const QRectF area = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  QPainterPath clip;
  clip.addRoundedRect(area, 7, 7);
  p.setClipPath(clip);
  if (isTabStyle_) paintTabStyle(p, area);
  else paintLayout(p, area);
  p.setClipping(false);
  p.setPen(QPen(sketch().line, 1));
  p.setBrush(Qt::NoBrush);
  p.drawRoundedRect(area, 7, 7);
}

// Only the tab's shape: the real strip's active tab (tabSurfacePath and the
// style's own colors, at real size, scaled down) beside an inactive one, over
// the band of toolbar the active tab joins.
void AppearancePreview::paintTabStyle(QPainter &p, const QRectF &area) const {
  using namespace dalinira::desktop_tabs;
  const TabAppearance &a = tabAppearance(style_);
  const bool light = tabsUseLightTheme();
  const int stripHeight = a.layout.tabHeight > 0 ? a.layout.tabHeight : 40;
  constexpr qreal kToolbarBand = 9;
  const qreal virtualHeight = stripHeight + kToolbarBand + 3;
  const qreal scale = area.height() / virtualHeight;
  const qreal virtualWidth = area.width() / scale;
  const Sketch s = sketch();
  const QColor placeholder = light ? QColor(20, 40, 60, 55) : QColor(255, 255, 255, 55);

  p.save();
  p.translate(area.topLeft() + QPointF(0, 3 * scale));
  p.scale(scale, scale);
  p.fillRect(QRectF(0, -3, virtualWidth, virtualHeight), s.strip);
  p.fillRect(QRectF(0, stripHeight, virtualWidth, kToolbarBand + 3), a.activeFill);

  constexpr qreal kTabWidth = 150;
  for (int i = 0; i < 2; ++i) {
    const QRectF r(14 + i * kTabWidth, 0, kTabWidth, stripHeight);
    const bool active = i == 0;
    if (active) {
      QPen outline(a.outline, 1.0);
      outline.setCapStyle(Qt::RoundCap);
      outline.setJoinStyle(Qt::RoundJoin);
      p.setPen(a.outline.alpha() > 0 ? outline : QPen(Qt::NoPen));
      p.setBrush(a.activeFill);
      p.drawPath(tabSurfacePath(r, stripHeight, style_, true));
    } else if (style_ == TabStyle::FloatingPill) {
      p.setPen(Qt::NoPen);
      p.setBrush(light ? QColor(20, 40, 60, 14) : QColor(255, 255, 255, 12));
      p.drawPath(tabSurfacePath(r, stripHeight, style_, false));
    } else if (a.separator.alpha() > 0) {
      p.setPen(QPen(a.separator, 1.5));
      p.drawLine(QPointF(r.right() - 0.5, a.separatorTopInset), QPointF(r.right() - 0.5, stripHeight - a.separatorBottomInset));
    }
    const QRectF surface = tabSurfaceRect(r, style_, active);
    const qreal cy = surface.center().y();
    roundedBar(p, QRectF(surface.left() + 14, cy - 7, 14, 14), active ? s.accent : placeholder);
    roundedBar(p, QRectF(surface.left() + 36, cy - 4, surface.width() - 66, 8), active ? a.activeText : placeholder);
  }
  p.restore();
}

// A small window: tab strip or side panel, toolbar and page.
void AppearancePreview::paintLayout(QPainter &p, const QRectF &area) const {
  const Sketch s = sketch();
  p.fillRect(area, s.frame);
  const qreal w = area.width(), h = area.height(), x0 = area.left(), y0 = area.top();
  const qreal bar = h * 0.2;
  const auto pageLines = [&](const QRectF &page) {
    roundedBar(p, QRectF(page.left() + page.width() * 0.12, page.top() + page.height() * 0.28, page.width() * 0.5, 3.5), s.line);
    roundedBar(p, QRectF(page.left() + page.width() * 0.12, page.top() + page.height() * 0.28 + 8, page.width() * 0.72, 3.5), s.line);
  };
  const auto toolbar = [&](const QRectF &r) {
    p.fillRect(r, s.chrome);
    roundedBar(p, QRectF(r.left() + r.width() * 0.2, r.center().y() - 2, r.width() * 0.6, 4), s.line);
  };
  const auto sideTabs = [&](const QRectF &panel) {
    p.fillRect(panel, s.chrome);
    for (int i = 0; i < 4; ++i) {
      const QRectF row(panel.left() + 4, panel.top() + 6 + i * 9, panel.width() - 8, 5);
      roundedBar(p, row, i == 0 ? s.accent : s.line);
    }
  };
  const QString &id = layoutId_;
  if (id == QLatin1String("left_panel") || id == QLatin1String("right_panel")) {
    const bool left = id == QLatin1String("left_panel");
    const qreal panelW = w * 0.3;
    const QRectF panel(left ? x0 : x0 + w - panelW, y0, panelW, h);
    const QRectF rest(left ? x0 + panelW : x0, y0, w - panelW, h);
    sideTabs(panel);
    toolbar(QRectF(rest.left(), rest.top(), rest.width(), bar));
    const QRectF page(rest.left(), rest.top() + bar, rest.width(), rest.height() - bar);
    p.fillRect(page, s.page);
    p.fillRect(QRectF(left ? panel.right() - 1 : panel.left(), y0, 1, h), s.line);
    pageLines(page);
  } else if (id == QLatin1String("floating_panel")) {
    toolbar(QRectF(x0, y0, w, bar));
    const QRectF page(x0, y0 + bar, w, h - bar);
    p.fillRect(page, s.page);
    pageLines(page.adjusted(w * 0.3, 0, 0, 0));
    // The panel floats over the full-width page.
    const QRectF panel(x0 + 4, page.top() + 4, w * 0.3, page.height() - 8);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 60));
    p.drawRoundedRect(panel.translated(0, 2), 4, 4);
    QPainterPath shape;
    shape.addRoundedRect(panel, 4, 4);
    p.save();
    p.setClipPath(shape);
    sideTabs(panel);
    p.restore();
    p.setPen(QPen(s.accent, 1, Qt::DashLine));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(panel, 4, 4);
  } else {
    // Classic: tabs on top, then the toolbar.
    for (int i = 0; i < 3; ++i) {
      const QRectF tab(x0 + 5 + i * (w * 0.27), y0 + 3, w * 0.25, bar - 3);
      QPainterPath shape;
      shape.addRoundedRect(tab.adjusted(0, 0, 0, 4), 3, 3);
      p.save();
      p.setClipRect(tab);
      p.fillPath(shape, i == 0 ? s.chrome : QColor(s.chrome.red(), s.chrome.green(), s.chrome.blue(), 90));
      p.restore();
      roundedBar(p, QRectF(tab.left() + 4, tab.center().y() - 1.5, tab.width() * 0.5, 3), i == 0 ? s.accent : s.line);
    }
    toolbar(QRectF(x0, y0 + bar, w, bar));
    const QRectF page(x0, y0 + 2 * bar, w, h - 2 * bar);
    p.fillRect(page, s.page);
    pageLines(page);
  }
}

QIcon twoToneIcon(const QString &resource, const QColor &normal, const QColor &checked) {
  const QIcon source(resource);
  QIcon icon;
  for (const int size : {16, 18, 20, 24, 32}) {
    for (const auto &[color, state] : {std::pair{normal, QIcon::Off}, std::pair{checked, QIcon::On}}) {
      QPixmap pixmap = source.pixmap(QSize(size, size));
      QPainter painter(&pixmap);
      painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
      painter.fillRect(pixmap.rect(), color);
      painter.end();
      icon.addPixmap(pixmap, QIcon::Normal, state);
      icon.addPixmap(pixmap, QIcon::Active, state);
    }
  }
  return icon;
}

}  // namespace dalinira::settings
