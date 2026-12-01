#pragma once
#include <QMainWindow>
#include <QUrl>
#include <QSet>
class BrowserProfileService;
class DownloadUiModel;
class MediaDownloadService;
class QLabel;
class BookmarkEditor;
class QTreeWidget;
class QTreeWidgetItem;
class QLineEdit;
class QPushButton;
class QSplitter;

class BookmarksLibrary final : public QMainWindow {
  Q_OBJECT
 public:
  explicit BookmarksLibrary(BrowserProfileService *profile, QWidget *parent = nullptr, MediaDownloadService *media = nullptr);
  bool importFromFile(const QString &path);
  bool exportToFile(const QString &path);
  bool backupToFile(const QString &path);
  void updateFavicon(const QUrl &url, const QIcon &icon);
  void selectSection(const QString &section);
  void refreshAppearance();
 signals:
  void openUrlRequested(const QUrl &url);
  void faviconRequested(const QUrl &url);
 protected:
  void closeEvent(QCloseEvent *event) override;
 private:
  void rebuildTree();
  void refreshItems();
  void selectItem();
  void openSelected();
  void removeSelected();
  void createFolder();
  void renameFolder();
  void removeFolder();
  QString currentFolder() const;
  BrowserProfileService *profile_;
  DownloadUiModel *downloads_;
  QLabel *status_;
  QPushButton *downloadAction_, *downloadCancel_, *reveal_;
  QSet<QString> requestedFavicons_;
  QString section_ = QStringLiteral("bookmarks");
  QTreeWidget *tree_, *items_;
  QLineEdit *search_;
  BookmarkEditor *editor_;
  QPushButton *newBookmark_, *newFolder_, *renameFolder_, *removeFolder_, *open_, *remove_;
  QSplitter *splitter_, *detailsSplitter_;
};
