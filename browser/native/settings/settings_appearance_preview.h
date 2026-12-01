#pragma once

#include <QColor>
#include <QIcon>
#include <QString>
#include <QWidget>

#include "desktop_tabs/tab_drag_types.h"

namespace dalinira::settings {

// A miniature of a tab style or of a browser layout, shown on the
// Appearance cards. A tab style is painted with the real tab strip's
// geometry (tabSurfacePath and the style's own colors), scaled down; a layout
// is a sketch of the window: where the tabs, toolbar and page go.
class AppearancePreview final : public QWidget {
 public:
  AppearancePreview(dalinira::desktop_tabs::TabStyle style, QWidget *parent = nullptr);
  // classic, left_panel, right_panel or floating_panel.
  AppearancePreview(const QString &layoutId, QWidget *parent = nullptr);

 protected:
  void paintEvent(QPaintEvent *event) override;

 private:
  void paintTabStyle(class QPainter &painter, const QRectF &area) const;
  void paintLayout(class QPainter &painter, const QRectF &area) const;

  bool isTabStyle_ = false;
  dalinira::desktop_tabs::TabStyle style_ = dalinira::desktop_tabs::TabStyle::ChromeCurved;
  QString layoutId_;
};

// An SVG icon in `normal` color, and in `checked` color when the button is
// checked (QIcon::On), for the theme switch.
QIcon twoToneIcon(const QString &resource, const QColor &normal, const QColor &checked);

}  // namespace dalinira::settings
