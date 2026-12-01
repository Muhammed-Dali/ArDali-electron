#pragma once

#include "tor/tor_browser_service.h"

#include <QPointer>
#include <QWidget>

class QLabel;
class QLineEdit;

namespace dalinira::tor {

// Native Qt landing page of an empty Tor tab. It only shows local, static
// content: no normal-profile history, bookmarks, Quick Access, passwords or
// search suggestions, and it makes no network request. Input is handed to the
// owner (searchSubmitted), which navigates the tab's isolated Tor Gecko view.
class TorNewTabPage final : public QWidget {
  Q_OBJECT

 public:
  explicit TorNewTabPage(TorBrowserService *service, QWidget *parent = nullptr);

  QLineEdit *searchField() const { return searchField_; }
  void refreshState();

 signals:
  void searchSubmitted(const QString &input);

 protected:
  void changeEvent(QEvent *event) override;
  void showEvent(QShowEvent *event) override;

 private:
  void applyTheme();
  void submit();

  QPointer<TorBrowserService> service_;
  QWidget *mark_ = nullptr;
  QLabel *titleLabel_ = nullptr;
  QLabel *statusIcon_ = nullptr;
  QLabel *statusLabel_ = nullptr;
  QWidget *searchFrame_ = nullptr;
  QLineEdit *searchField_ = nullptr;
  QLabel *isolationIcon_ = nullptr;
  QLabel *isolationLabel_ = nullptr;
  QLabel *noticeLabel_ = nullptr;
  bool applyingTheme_ = false;
};

}  // namespace dalinira::tor
