#ifndef DALINIRA_WINDOW_CAPTION_BUTTON_H_
#define DALINIRA_WINDOW_CAPTION_BUTTON_H_

#include <QToolButton>

namespace dalinira::window_chrome {

// (A QToolButton only because NavigationControlsController holds the caption
// buttons as QToolButton*; nothing here uses its menu or text.)
// A window caption button (minimize, maximize, restore, close) painted with
// QPainter: a 10x10 glyph centred in the button, drawn in the palette's
// WindowText so it follows the light and dark themes. No text, no assets.
// The click cell is the whole button; hover/pressed paint a centred rounded
// square (BrowserChromeMetrics::captionShapeSize), like the toolbar buttons.
class CaptionButton : public QToolButton {
  Q_OBJECT
public:
  enum class Kind { Minimize, Maximize, Restore, Close };

  explicit CaptionButton(Kind kind, QWidget *parent = nullptr);

  Kind kind() const { return kind_; }
  void setKind(Kind kind);

  QSize sizeHint() const override { return QSize(44, 40); }

protected:
  void paintEvent(QPaintEvent *event) override;

private:
  Kind kind_;
};

}  // namespace dalinira::window_chrome

#endif  // DALINIRA_WINDOW_CAPTION_BUTTON_H_
