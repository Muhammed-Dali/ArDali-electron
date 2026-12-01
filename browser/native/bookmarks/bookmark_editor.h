#pragma once
#include <QWidget>
#include <QUrl>
class BrowserProfileService;
class QLineEdit;
class QComboBox;
class QLabel;
class QPushButton;
class QDialog;

class BookmarkEditor final : public QWidget {
  Q_OBJECT
 public:
  explicit BookmarkEditor(BrowserProfileService *profile, QWidget *parent = nullptr);
  void setBookmark(const QUrl &url, const QString &title = {}, const QString &folder = QStringLiteral("toolbar"));
  bool save();
 signals:
  void saved(const QUrl &url);
  void removed();
 private:
  void refreshFolders();
  BrowserProfileService *profile_;
  QUrl original_;
  QLineEdit *name_, *url_, *tags_;
  QComboBox *folder_;
  QLabel *error_;
  QPushButton *remove_;
};
QDialog *openBookmarkEditor(BrowserProfileService *profile, const QUrl &url, const QString &title,
                            const QString &folder, QWidget *parent);
