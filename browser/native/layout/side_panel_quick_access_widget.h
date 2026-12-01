#pragma once
#include <QWidget>
#include <QIcon>
#include <QUrl>
#include <QVector>
#include <QHash>
class QLabel;
class QVBoxLayout;
class QToolButton;
class QScrollArea;
namespace dalinira::layout {
struct SidePanelQuickAccessItem {
  QUrl url;
  QString title;
  QIcon icon;
  bool active = false;
  bool loaded = false;
};

// Saved sites have stable rows even before they own a live browser tab.
class SidePanelQuickAccessWidget : public QWidget {
  Q_OBJECT
 public:
  explicit SidePanelQuickAccessWidget(QWidget *parent = nullptr);
  void setItems(const QVector<SidePanelQuickAccessItem> &items);
 signals:
  void activated(const QUrl &url);
  void removeRequested(const QUrl &url);
 private:
  QLabel *heading_ = nullptr;
  QVBoxLayout *rows_ = nullptr;
  QScrollArea *scroll_ = nullptr;
  QHash<QUrl, QToolButton *> buttons_;
};
}  // namespace dalinira::layout
