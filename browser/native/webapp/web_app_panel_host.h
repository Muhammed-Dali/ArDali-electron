#pragma once

#include <QIcon>
#include <QPointer>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>

class QLabel;
class QStackedWidget;
class QToolButton;

namespace dalinira::webapp {

// A web app window's feature panel (downloads, Pulse, sound effects): it
// covers the page area like a page of its own, with a back arrow, while the
// app's page stays the window's current tab underneath, never hidden,
// switched or reloaded, so its media keeps playing.
//
// Pages form a navigation stack: push() opens a page (or returns to it if it
// is already on the stack), back() returns to the previous one and, from the
// first, closes the panel. Pages stay alive (owned by the panel) between
// openings, so they keep their state.
class WebAppPanelHost final : public QWidget {
  Q_OBJECT
 public:
  // `host`: the top-level window (the panel's parent); `area`: the page area
  // the panel covers.
  WebAppPanelHost(QWidget *host, QWidget *area);

  void setBackIcon(const QIcon &icon);
  void setBackToolTip(const QString &toolTip);
  // Called whenever the panel shows (keeps it above a native page).
  void setOverlayHook(std::function<void(QWidget *)> hook);

  // `titleKey`: an i18n key, re-read on a language switch.
  void push(QWidget *page, const QString &titleKey);
  bool back();
  void closePanel();
  bool isOpen() const { return !stack_.isEmpty(); }
  int depth() const { return static_cast<int>(stack_.size()); }
  QWidget *currentPage() const;
  bool contains(QWidget *page) const;
  void relayout();
  void retranslate();

 signals:
  void openedChanged(bool open);
  void currentPageChanged(QWidget *page);

 protected:
  bool eventFilter(QObject *watched, QEvent *event) override;
  void keyPressEvent(QKeyEvent *event) override;

 private:
  struct Entry {
    QPointer<QWidget> page;
    QString titleKey;
  };
  void showCurrent();
  QPointer<QWidget> host_;
  QPointer<QWidget> area_;
  QToolButton *backButton_ = nullptr;
  QLabel *title_ = nullptr;
  QStackedWidget *pages_ = nullptr;
  QVector<Entry> stack_;
  std::function<void(QWidget *)> overlayHook_;
};

}  // namespace dalinira::webapp
