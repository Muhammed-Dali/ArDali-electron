#ifndef DALINIRA_DESKTOP_TABS_TAB_GROUP_LAUNCHER_POPUP_H_
#define DALINIRA_DESKTOP_TABS_TAB_GROUP_LAUNCHER_POPUP_H_

#include <QWidget>

class QKeyEvent;

namespace dalinira::desktop_tabs {

class TabGroupLauncherPopup : public QWidget {
  Q_OBJECT
 public:
  explicit TabGroupLauncherPopup(QWidget *parent = nullptr);
  ~TabGroupLauncherPopup() override = default;

  void showBelow(QWidget *anchorWidget);
  void refreshAppearance();

 signals:
  void createGroupRequested();

 protected:
  void keyPressEvent(QKeyEvent *event) override;

 private:
  void setupUi();
};

}  // namespace dalinira::desktop_tabs

#endif  // DALINIRA_DESKTOP_TABS_TAB_GROUP_LAUNCHER_POPUP_H_
