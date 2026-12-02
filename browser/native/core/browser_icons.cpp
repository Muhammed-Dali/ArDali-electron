#include "browser_icons.h"
#include "search_engine_definition.h"

#include <QFile>
#include <QGuiApplication>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmapCache>
#include <QSvgRenderer>

#include <cmath>
#include <functional>

namespace {
QPixmap renderTinted(const QString &path, int size, const QColor &color) {
  QSvgRenderer renderer(path);
  QPixmap source(size, size);
  source.fill(Qt::transparent);
  QPainter sourcePainter(&source);
  renderer.render(&sourcePainter, QRectF(0, 0, size, size));
  sourcePainter.end();
  QPainter tintPainter(&source);
  tintPainter.setCompositionMode(QPainter::CompositionMode_SourceIn);
  tintPainter.fillRect(source.rect(), color);
  return source;
}

// The browser's own icons follow the theme when they are drawn, not when
// they are created: a theme switch recolors every toolbar, menu and page
// icon already set on a widget (the application palette decides).
struct IconColors {
  QColor normal, active, disabled;
};
const IconColors kDarkIcons{QColor(QStringLiteral("#b8c5d6")), QColor(QStringLiteral("#eff7ff")), QColor(QStringLiteral("#687584"))};
const IconColors kLightIcons{QColor(QStringLiteral("#3d4b5a")), QColor(QStringLiteral("#101820")), QColor(QStringLiteral("#a3afbb"))};
const IconColors kDarkArrows{QColor(QStringLiteral("#e8eaed")), QColor(QStringLiteral("#ffffff")), QColor(QStringLiteral("#687584"))};
const IconColors kLightArrows{QColor(QStringLiteral("#2f3b48")), QColor(QStringLiteral("#101820")), QColor(QStringLiteral("#a3afbb"))};

bool lightApplicationTheme() {
  return qobject_cast<QGuiApplication *>(QCoreApplication::instance()) &&
         QGuiApplication::palette().color(QPalette::Window).lightness() >= 128;
}

class ThemedIconEngine final : public QIconEngine {
 public:
  using Renderer = std::function<QPixmap(int size, const QColor &color)>;
  ThemedIconEngine(QString key, Renderer renderer, IconColors dark, IconColors light)
      : key_(std::move(key)), renderer_(std::move(renderer)), dark_(dark), light_(light) {}
  QIconEngine *clone() const override { return new ThemedIconEngine(*this); }
  QString key() const override { return QStringLiteral("DaliNiraThemedIcon"); }
  QSize actualSize(const QSize &size, QIcon::Mode, QIcon::State) override {
    const int side = std::min(size.width(), size.height());
    return {side, side};
  }
  QList<QSize> availableSizes(QIcon::Mode, QIcon::State) override {
    return {{16, 16}, {18, 18}, {20, 20}, {24, 24}, {32, 32}, {36, 36}, {48, 48}, {64, 64}};
  }
  QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override {
    return renderPixmap(size, mode, state, 1.0, true);
  }
  QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State, qreal scale) override {
    // Qt < 6.8 passes a device-pixel-sized QSize here; 6.8+ passes the
    // device-independent size. Normalize that API difference before rendering.
#if QT_VERSION < QT_VERSION_CHECK(6, 8, 0)
    constexpr bool sizeIsPhysical = true;
#else
    constexpr bool sizeIsPhysical = false;
#endif
    return renderPixmap(size, mode, QIcon::Off, scale, sizeIsPhysical);
  }
  void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override {
    const qreal scale = painter->device() ? painter->device()->devicePixelRatioF() : 1.0;
    const int side = std::min(rect.width(), rect.height());
    const QPixmap pm = renderPixmap(QSize(side, side), mode, state, scale, false);
    painter->drawPixmap(QRect(rect.x() + (rect.width() - side) / 2, rect.y() + (rect.height() - side) / 2, side, side), pm);
  }

 private:
  QPixmap renderPixmap(const QSize &size, QIcon::Mode mode, QIcon::State, qreal scale,
                       bool sizeIsPhysical) {
    const qreal outputScale = sizeIsPhysical ? 1.0 : scale;
    const int side = std::max(1, static_cast<int>(std::lround(std::min(size.width(), size.height()) * outputScale)));
    const IconColors &colors = lightApplicationTheme() ? light_ : dark_;
    QColor selectedColor = colors.active;
    if (qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
      const QColor highlight = QGuiApplication::palette().color(QPalette::Highlight);
      if (highlight.isValid()) selectedColor = highlight;
    }
    const QColor color = mode == QIcon::Disabled ? colors.disabled
                       : mode == QIcon::Selected ? selectedColor
                       : mode == QIcon::Active ? colors.active : colors.normal;
    const QString cacheKey = QStringLiteral("dalinira-icon:%1:%2:%3").arg(key_).arg(side).arg(color.rgba());
    QPixmap result;
    if (!QPixmapCache::find(cacheKey, &result)) {
      result = renderer_(side, color);
      QPixmapCache::insert(cacheKey, result);
    }
    result.setDevicePixelRatio(scale);
    return result;
  }
  QString key_;
  Renderer renderer_;
  IconColors dark_, light_;
};

QIcon themedIcon(const QString &key, ThemedIconEngine::Renderer renderer, const IconColors &dark, const IconColors &light) {
  return QIcon(new ThemedIconEngine(key, std::move(renderer), dark, light));
}
}

QString BrowserIcons::resourcePath(BrowserIcon id) {
  switch (id) {
    case BrowserIcon::BookmarkAdd: return QStringLiteral(":/browser-icons/bookmark-add.svg");
    case BrowserIcon::BookmarkEdit: return QStringLiteral(":/browser-icons/bookmark-edit.svg");
    case BrowserIcon::BookmarksLibrary: return QStringLiteral(":/browser-icons/bookmarks-library.svg");
    case BrowserIcon::BookmarksToolbar: return QStringLiteral(":/browser-icons/bookmarks-toolbar.svg");
    case BrowserIcon::BookmarksMenu: return QStringLiteral(":/browser-icons/bookmarks-menu.svg");
    case BrowserIcon::BookmarksOther: return QStringLiteral(":/browser-icons/bookmarks-other.svg");
    case BrowserIcon::Tags: return QStringLiteral(":/browser-icons/tags.svg");
    case BrowserIcon::FolderOpen: return QStringLiteral(":/browser-icons/folder-open.svg");
    case BrowserIcon::BookmarksImport: return QStringLiteral(":/browser-icons/bookmarks-import.svg");
    case BrowserIcon::BookmarksExport: return QStringLiteral(":/browser-icons/bookmarks-export.svg");
    case BrowserIcon::BookmarksBackup: return QStringLiteral(":/browser-icons/bookmarks-backup.svg");
    case BrowserIcon::BookmarksOrganize: return QStringLiteral(":/browser-icons/bookmarks-organize.svg");
    case BrowserIcon::Pause: return QStringLiteral(":/browser-icons/pause.svg");
    case BrowserIcon::Website: return QStringLiteral(":/browser-icons/website.svg");
    case BrowserIcon::Startup: return QStringLiteral(":/browser-icons/startup.svg");
    case BrowserIcon::Home: return QStringLiteral(":/browser-icons/home.svg");
    case BrowserIcon::Appearance: return QStringLiteral(":/browser-icons/appearance.svg");
    case BrowserIcon::Performance: return QStringLiteral(":/browser-icons/performance.svg");
    case BrowserIcon::Content: return QStringLiteral(":/browser-icons/content.svg");
    case BrowserIcon::Privacy: return QStringLiteral(":/browser-icons/privacy.svg");
    case BrowserIcon::LangPassword: return QStringLiteral(":/side-widget-icons/lang-password.png");
    case BrowserIcon::Search: return QStringLiteral(":/browser-icons/search.svg");
    case BrowserIcon::Password: return QStringLiteral(":/browser-icons/password.svg");
    case BrowserIcon::Bookmark: return QStringLiteral(":/browser-icons/bookmark.svg");
    case BrowserIcon::BookmarkFilled: return QStringLiteral(":/browser-icons/bookmark-filled.svg");
    case BrowserIcon::Download: return QStringLiteral(":/browser-icons/download.svg");
    case BrowserIcon::WebAppInstall: return QStringLiteral(":/browser-icons/web-app-install.svg");
    case BrowserIcon::WebAppOpen: return QStringLiteral(":/browser-icons/web-app-open.svg");
    case BrowserIcon::Language: return QStringLiteral(":/browser-icons/language.svg");
    case BrowserIcon::Translate: return QStringLiteral(":/browser-icons/language.svg");
    case BrowserIcon::Accessibility: return QStringLiteral(":/browser-icons/accessibility.svg");
    case BrowserIcon::Settings: return QStringLiteral(":/browser-icons/settings.svg");
    case BrowserIcon::Reset: return QStringLiteral(":/browser-icons/reset.svg");
    case BrowserIcon::Info: return QStringLiteral(":/browser-icons/info.svg");
    case BrowserIcon::NewTab: return QStringLiteral(":/browser-icons/new-tab.svg");
    case BrowserIcon::Window: return QStringLiteral(":/browser-icons/window.svg");
    case BrowserIcon::Incognito: return QStringLiteral(":/browser-icons/incognito.svg");
    case BrowserIcon::History: return QStringLiteral(":/browser-icons/history.svg");
    case BrowserIcon::Zoom: return QStringLiteral(":/browser-icons/zoom.svg");
    case BrowserIcon::Print: return QStringLiteral(":/browser-icons/print.svg");
    case BrowserIcon::Save: return QStringLiteral(":/browser-icons/save.svg");
    case BrowserIcon::Tools: return QStringLiteral(":/browser-icons/tools.svg");
    case BrowserIcon::Pulse: return QStringLiteral(":/browser-icons/pulse.svg");
    case BrowserIcon::Help: return QStringLiteral(":/browser-icons/help.svg");
    case BrowserIcon::Exit: return QStringLiteral(":/browser-icons/exit.svg");
    case BrowserIcon::Folder: return QStringLiteral(":/browser-icons/folder.svg");
    case BrowserIcon::Brush: return QStringLiteral(":/browser-icons/brush.svg");
    case BrowserIcon::Trash: return QStringLiteral(":/browser-icons/trash.svg");
    case BrowserIcon::Grid: return QStringLiteral(":/browser-icons/grid.svg");
    case BrowserIcon::Clock: return QStringLiteral(":/browser-icons/clock.svg");
    case BrowserIcon::Cards: return QStringLiteral(":/browser-icons/cards.svg");
    case BrowserIcon::Video: return QStringLiteral(":/browser-icons/video.svg");
    case BrowserIcon::Music: return QStringLiteral(":/browser-icons/music.svg");
    case BrowserIcon::Play: return QStringLiteral(":/browser-icons/play.svg");
    case BrowserIcon::Clipboard: return QStringLiteral(":/browser-icons/clipboard.svg");
    case BrowserIcon::More: return QStringLiteral(":/browser-icons/more.svg");
    case BrowserIcon::Close: return QStringLiteral(":/browser-icons/close.svg");
    case BrowserIcon::Audio: return QStringLiteral(":/browser-icons/audio.svg");
    case BrowserIcon::Memory: return QStringLiteral(":/browser-icons/memory.svg");
    case BrowserIcon::Location: return QStringLiteral(":/browser-icons/location.svg");
    case BrowserIcon::Camera: return QStringLiteral(":/browser-icons/camera.svg");
    case BrowserIcon::Microphone: return QStringLiteral(":/browser-icons/microphone.svg");
    case BrowserIcon::Notification: return QStringLiteral(":/browser-icons/notification.svg");
    case BrowserIcon::Cookie: return QStringLiteral(":/browser-icons/cookie.svg");
    case BrowserIcon::Javascript: return QStringLiteral(":/browser-icons/javascript.svg");
    case BrowserIcon::Image: return QStringLiteral(":/browser-icons/image.svg");
    case BrowserIcon::Popup: return QStringLiteral(":/browser-icons/popup.svg");
    case BrowserIcon::ChevronRight: return QStringLiteral(":/browser-icons/chevron-right.svg");
    case BrowserIcon::ChevronUp: return QStringLiteral(":/browser-icons/chevron-up.svg");
    case BrowserIcon::FindInPage: return QStringLiteral(":/browser-icons/find-in-page.svg");
    case BrowserIcon::ChevronDown: return QStringLiteral(":/browser-icons/chevron-down.svg");
    case BrowserIcon::Fonts: return QStringLiteral(":/browser-icons/fonts.svg");
    case BrowserIcon::Mouse: return QStringLiteral(":/browser-icons/mouse.svg");
    case BrowserIcon::Pdf: return QStringLiteral(":/browser-icons/pdf.svg");
    case BrowserIcon::LocationSlash: return QStringLiteral(":/browser-icons/location-slash.svg");
    case BrowserIcon::CameraSlash: return QStringLiteral(":/browser-icons/camera-slash.svg");
    case BrowserIcon::MicrophoneSlash: return QStringLiteral(":/browser-icons/microphone-slash.svg");
    case BrowserIcon::NotificationSlash: return QStringLiteral(":/browser-icons/notification-slash.svg");
    case BrowserIcon::ArrowLeft: return QStringLiteral(":/browser-icons/arrow-left.svg");
    case BrowserIcon::ArrowRight: return {};
    case BrowserIcon::Reload: return {};
    case BrowserIcon::Stop: return QStringLiteral(":/browser-icons/close.svg");
    case BrowserIcon::JavascriptSlash: return QStringLiteral(":/browser-icons/javascript-slash.svg");
    case BrowserIcon::ImageSlash: return QStringLiteral(":/browser-icons/image-slash.svg");
    case BrowserIcon::PopupSlash: return QStringLiteral(":/browser-icons/popup-slash.svg");
    case BrowserIcon::ProtectedContent: return QStringLiteral(":/browser-icons/protected-content.svg");
    case BrowserIcon::InsecureContent: return QStringLiteral(":/browser-icons/insecure-content.svg");
    case BrowserIcon::SiteData: return QStringLiteral(":/browser-icons/site-data.svg");
    case BrowserIcon::JsOptimize: return QStringLiteral(":/browser-icons/js-optimize.svg");
    case BrowserIcon::Fullscreen: return QStringLiteral(":/browser-icons/fullscreen.svg");
    case BrowserIcon::Tune: return QStringLiteral(":/browser-icons/tune.svg");
    case BrowserIcon::Mail: return QStringLiteral(":/browser-icons/mail.svg");
    case BrowserIcon::Keyboard: return QStringLiteral(":/browser-icons/keyboard.svg");
  }
  return {};
}

QIcon BrowserIcons::backIcon() {
  return themedIcon(QStringLiteral("back"), [](int size, const QColor &color) {
    const qreal S = size;
    const qreal stroke = std::max(1.5, S * (2.0 / 24.0));
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    QPen pen(color);
    pen.setWidthF(stroke);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);

    const qreal cx = S * 0.5;
    const qreal cy = S * 0.5;
    p.drawLine(QPointF(cx + S * 0.28, cy), QPointF(cx - S * 0.26, cy));
    QPainterPath chevron;
    chevron.moveTo(cx - S * 0.02, cy - S * 0.25);
    chevron.lineTo(cx - S * 0.26, cy);
    chevron.lineTo(cx - S * 0.02, cy + S * 0.25);
    p.drawPath(chevron);
    return pm;
  }, kDarkArrows, kLightArrows);
}

QIcon BrowserIcons::forwardIcon() {
  return themedIcon(QStringLiteral("forward"), [](int size, const QColor &color) {
    const qreal S = size;
    const qreal stroke = std::max(1.5, S * (2.0 / 24.0));
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    QPen pen(color);
    pen.setWidthF(stroke);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);

    const qreal cx = S * 0.5;
    const qreal cy = S * 0.5;
    p.drawLine(QPointF(cx - S * 0.28, cy), QPointF(cx + S * 0.26, cy));
    QPainterPath chevron;
    chevron.moveTo(cx + S * 0.02, cy - S * 0.25);
    chevron.lineTo(cx + S * 0.26, cy);
    chevron.lineTo(cx + S * 0.02, cy + S * 0.25);
    p.drawPath(chevron);
    return pm;
  }, kDarkArrows, kLightArrows);
}

QIcon BrowserIcons::reloadIcon() {
  return themedIcon(QStringLiteral("reload"), [](int size, const QColor &color) {
    const qreal S = size;
    const qreal stroke = std::max(1.5, S * (2.0 / 24.0));
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);

    const qreal cx = S * 0.5;
    const qreal cy = S * 0.5;
    const qreal r  = S * 0.29;
    const QRectF bounds(cx - r, cy - r, 2 * r, 2 * r);

    // --- Arc ---
    // Qt drawArc: 0° = 3 o'clock, angles increase CCW, negative span = CW sweep.
    // Start at 90° (12 o'clock), sweep 295° clockwise → ends at ~10-11 o'clock.
    // The gap (≈65°) sits at the top of the circle where the arrowhead will be.
    QPen pen(color);
    pen.setWidthF(stroke);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawArc(bounds, 90 * 16, -295 * 16);

    // --- Arrowhead ---
    // Position: arc START = 90° in Qt = 12 o'clock = (cx, cy - r)
    // CW tangent formula at Qt angle θ (derived from d/dθ of circle pos, negated):
    //   t = (sin(θ), cos(θ))  in screen coords (Y-down)
    // Verified:  θ=90°  → (1,  0) = rightward  ✓ (CW at 12 o'clock)
    //            θ=0°   → (0,  1) = downward    ✓ (CW at  3 o'clock)
    //            θ=270° → (-1, 0) = leftward    ✓ (CW at  6 o'clock)
    //            θ=180° → (0, -1) = upward      ✓ (CW at  9 o'clock)
    const qreal arrowRad = 90.0 * M_PI / 180.0;  // 12 o'clock

    const qreal tipX = cx + r * std::cos(arrowRad);       // = cx
    const qreal tipY = cy - r * std::sin(arrowRad);       // = cy - r  (top)

    // CW tangent: (sin θ, cos θ) in screen coords
    const qreal tx = std::sin(arrowRad);   //  1.0  (rightward)
    const qreal ty = std::cos(arrowRad);   //  0.0

    // Inward normal (toward center, perpendicular to tangent, rotated 90° CCW from tangent):
    // n = (-cos θ, sin θ)
    const qreal nx = -std::cos(arrowRad);  //  0.0
    const qreal ny =  std::sin(arrowRad);  //  1.0  (downward = toward center from top)

    // Triangle: tip points in CW direction, base extends behind + sideways
    const qreal ahead = S * 0.145;   // depth (along tangent, behind tip)
    const qreal aside = S * 0.090;   // half-width (perpendicular)

    QPointF pt0(tipX, tipY);
    QPointF pt1(tipX - tx * ahead + nx * aside, tipY - ty * ahead + ny * aside);
    QPointF pt2(tipX - tx * ahead - nx * aside, tipY - ty * ahead - ny * aside);

    p.setPen(Qt::NoPen);
    p.setBrush(color);
    QPolygonF arrow;
    arrow << pt0 << pt1 << pt2;
    p.drawPolygon(arrow);

    return pm;
  }, kDarkArrows, kLightArrows);
}


QIcon BrowserIcons::stopIcon() {
  return themedIcon(QStringLiteral("stop"), [](int size, const QColor &color) {
    const qreal S = size;
    const qreal stroke = std::max(1.5, S * (2.0 / 24.0));
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    QPen pen(color);
    pen.setWidthF(stroke);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    p.setPen(pen);

    const qreal cx = S * 0.5;
    const qreal cy = S * 0.5;
    const qreal half = S * 0.20;
    p.drawLine(QPointF(cx - half, cy - half), QPointF(cx + half, cy + half));
    p.drawLine(QPointF(cx + half, cy - half), QPointF(cx - half, cy + half));
    return pm;
  }, kDarkArrows, kLightArrows);
}

QIcon untintedBrandIcon(const QString &path) {
  QIcon icon;
  icon.addFile(path, QSize(), QIcon::Normal, QIcon::Off);
  icon.addFile(path, QSize(), QIcon::Active, QIcon::Off);
  icon.addFile(path, QSize(), QIcon::Selected, QIcon::Off);
  return icon;
}

QIcon BrowserIcons::icon(BrowserIcon id) {
  if (id == BrowserIcon::LangPassword) return untintedBrandIcon(resourcePath(id));
  switch (id) {
    case BrowserIcon::ArrowLeft: return backIcon();
    case BrowserIcon::ArrowRight: return forwardIcon();
    case BrowserIcon::Reload: return reloadIcon();
    case BrowserIcon::Stop: return stopIcon();
    default: break;
  }
  const QString path = resourcePath(id);
  return themedIcon(path, [path](int size, const QColor &color) { return renderTinted(path, size, color); },
                    kDarkIcons, kLightIcons);
}

QIcon BrowserIcons::darkIcon(BrowserIcon id) {
  if (id == BrowserIcon::LangPassword) return icon(id);
  const QString path = resourcePath(id);
  // Navigation glyphs are painted by the existing icon engine rather than
  // stored in SVG resources. Preserve their geometry and tint their alpha.
  if (path.isEmpty()) {
    const QIcon source = icon(id);
    return themedIcon(QStringLiteral("dark-generated-%1").arg(int(id)), [source](int size, const QColor &color) {
      QPixmap result = source.pixmap(QSize(size, size), 1.0);
      QPainter painter(&result); painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
      painter.fillRect(result.rect(), color); return result;
    }, kDarkIcons, kDarkIcons);
  }
  return themedIcon(path, [path](int size, const QColor &color) { return renderTinted(path, size, color); },
                    kDarkIcons, kDarkIcons);
}

QIcon BrowserIcons::bookmarkIcon(bool saved) {
  return icon(saved ? BrowserIcon::BookmarkFilled : BrowserIcon::Bookmark);
}

QIcon BrowserIcons::tintedIcon(BrowserIcon id, const QColor &normal, const QColor &active,
                               const QColor &disabled) {
  if (id == BrowserIcon::LangPassword) return icon(id); // Preserve the bee-shield's colours.
  QIcon result;
  const QString path = resourcePath(id);
  for (const int size : {16, 18, 20, 24, 32, 48}) {
    result.addPixmap(renderTinted(path, size, normal), QIcon::Normal, QIcon::Off);
    result.addPixmap(renderTinted(path, size, active), QIcon::Active, QIcon::Off);
    result.addPixmap(renderTinted(path, size, active), QIcon::Selected, QIcon::Off);
    result.addPixmap(renderTinted(path, size, disabled), QIcon::Disabled, QIcon::Off);
  }
  return result;
}

QIcon BrowserIcons::appIcon() {
  const QIcon windowIcon = QGuiApplication::windowIcon();
  if (!windowIcon.isNull()) return windowIcon;
  QIcon icon;
  for (const int size : {16, 24, 32, 48, 64, 128, 256, 512}) {
    QString path = QStringLiteral(":/assets/icons/dalinira-browser-%1.png").arg(size);
    if (!QFile::exists(path)) path = QStringLiteral(":/icons/dalinira-browser-%1.png").arg(size);
    if (QFile::exists(path)) {
      icon.addFile(path, QSize(size, size), QIcon::Normal, QIcon::Off);
      icon.addFile(path, QSize(size, size), QIcon::Active, QIcon::Off);
      icon.addFile(path, QSize(size, size), QIcon::Selected, QIcon::Off);
    }
  }
  return icon;
}

QIcon BrowserIcons::incognitoIcon() {
  QIcon result;
  const QString path = resourcePath(BrowserIcon::Incognito);
  for (const int size : {16, 18, 20, 24, 32, 36, 48, 64}) {
    result.addPixmap(renderTinted(path, size, QColor(QStringLiteral("#ffffff"))), QIcon::Normal, QIcon::Off);
    result.addPixmap(renderTinted(path, size, QColor(QStringLiteral("#eff7ff"))), QIcon::Selected, QIcon::Off);
    result.addPixmap(renderTinted(path, size, QColor(QStringLiteral("#8899aa"))), QIcon::Disabled, QIcon::Off);
  }
  return result;
}

QIcon BrowserIcons::youtubeIcon() {
  QIcon icon;
  for (const int size : {16, 18, 20, 24, 32, 36, 48, 64}) {
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);

    // Red rounded background
    const qreal r = size * 0.22;
    const QRectF rect(0, size * 0.16, size, size * 0.68);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(QStringLiteral("#ff0033")));
    p.drawRoundedRect(rect, r, r);

    // White play triangle
    QPainterPath path;
    const qreal cx = size * 0.50;
    const qreal cy = size * 0.50;
    const qreal h = size * 0.20;
    path.moveTo(cx - h * 0.7, cy - h);
    path.lineTo(cx + h * 0.9, cy);
    path.lineTo(cx - h * 0.7, cy + h);
    path.closeSubpath();
    p.setBrush(Qt::white);
    p.drawPath(path);

    icon.addPixmap(pm);
  }
  return icon;
}

QIcon BrowserIcons::youtubeMusicIcon() {
  QIcon icon;
  for (const int size : {16, 18, 20, 24, 32, 36, 48, 64}) {
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);

    // Red circle
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(QStringLiteral("#ff0033")));
    p.drawEllipse(QRectF(0, 0, size, size));

    // Outer white concentric ring
    QPen ringPen(QColor(255, 255, 255, 200), std::max(1.0, size * 0.08));
    p.setPen(ringPen);
    p.setBrush(Qt::NoBrush);
    const qreal m = size * 0.18;
    p.drawEllipse(QRectF(m, m, size - 2 * m, size - 2 * m));

    // Inner white triangle
    QPainterPath path;
    const qreal cx = size * 0.52;
    const qreal cy = size * 0.50;
    const qreal h = size * 0.18;
    path.moveTo(cx - h * 0.6, cy - h);
    path.lineTo(cx + h * 0.8, cy);
    path.lineTo(cx - h * 0.6, cy + h);
    path.closeSubpath();
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::white);
    p.drawPath(path);

    icon.addPixmap(pm);
  }
  return icon;
}

QIcon BrowserIcons::searchEngineIcon(const QString &engineName) {
  QIcon engineIcon(dalinira::core::searchEngineResourcePath(engineName));
  if (!engineIcon.isNull()) return engineIcon;

  return icon(BrowserIcon::Search);
}

QIcon BrowserIcons::combinedMediaCaptureIcon() {
  QIcon result;
  for (const int size : {16, 18, 20, 24, 32, 48}) {
    QPixmap px(size, size);
    px.fill(Qt::transparent);
    QPainter p(&px);
    p.setRenderHint(QPainter::Antialiasing);
    const int subSize = size * 11 / 20;
    QPixmap cam = renderTinted(resourcePath(BrowserIcon::Camera), subSize, QColor(QStringLiteral("#58a6c7")));
    QPixmap mic = renderTinted(resourcePath(BrowserIcon::Microphone), subSize, QColor(QStringLiteral("#58a6c7")));
    p.drawPixmap(0, (size - subSize) / 2, cam);
    p.drawPixmap(size - subSize, (size - subSize) / 2, mic);
    p.end();
    result.addPixmap(px);
  }
  return result;
}

QIcon BrowserIcons::geckoIcon() {
  // The Gecko engine's logo (browser/assets/browser-icons/gecko, with its licence).
  return QIcon(QStringLiteral(":/browser-icons/gecko/firefox.png"));
}
