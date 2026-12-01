#pragma once

#include <QObject>
#include <QList>

class QWidget;
class QLineEdit;
class QToolButton;

namespace dalinira::layout {
class BrowserSidePanel;
class BrowserLayoutController;

// Moves the same navigation widgets between the classic toolbar and sidebar.
// Owns placement/sizing state only; navigation actions remain window actions.
class NavigationControlsController : public QObject {
  Q_OBJECT
 public:
  struct Controls {
    QWidget *navigationBar = nullptr;
    QWidget *topBar = nullptr;
    QLineEdit *address = nullptr;
    QToolButton *back = nullptr;
    QToolButton *forward = nullptr;
    QToolButton *reload = nullptr;
    QToolButton *bookmark = nullptr;
    QToolButton *menu = nullptr;
    QToolButton *minimize = nullptr;
    QToolButton *maximize = nullptr;
    QToolButton *close = nullptr;
  };

  NavigationControlsController(Controls controls, BrowserSidePanel *panel,
                               BrowserLayoutController *layout, QObject *parent = nullptr);
  void setInSidePanel(bool inSidePanel, bool fullScreen = false);
  bool inSidePanel() const { return inSidePanel_; }

 private:
  Controls controls_;
  BrowserSidePanel *sidePanel_ = nullptr;
  BrowserLayoutController *layoutController_ = nullptr;
  bool inSidePanel_ = false;
  QList<QWidget *> featureControls_;
};
}  // namespace dalinira::layout
