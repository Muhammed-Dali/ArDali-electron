#pragma once

#include <QWidget>

#include "media_download_service.h"
#include "local_media_routing.h"

class BrowserProfileService;
class GeneralDownloadManager;
struct GeneralDownloadJob;
class QLabel;
class QLineEdit;
class QPushButton;
class QComboBox;
class QCheckBox;
class QSpinBox;
class QNetworkAccessManager;
class QNetworkReply;
class QButtonGroup;
class QGridLayout;
class QHBoxLayout;
class QLayout;
class QProgressBar;
class QResizeEvent;
class QToolButton;
class QVBoxLayout;

class MediaDownloadPage final : public QWidget {
  Q_OBJECT
 public:
  explicit MediaDownloadPage(MediaDownloadService *service,
                             BrowserProfileService *profileService,
                             QWidget *parent = nullptr, bool sourceScoped = false);

  void setSourceUrl(const QUrl &url, bool analyzeImmediately = true);
  QUrl sourceUrl() const;

 signals:
  void internalMediaOpenRequested(const LocalMediaOpenRequest &request);

 protected:
  void resizeEvent(QResizeEvent *event) override;

 private:
  void analyzeInput();
  void applyAnalysis(const MediaAnalysisResult &result);
  void setAnalysisLoading(bool loading, const QString &message = {});
  void clearSourceAnalysis();
  void resumeDeferredSourceAnalysis();
  void setMode(const QString &mode);
  void refreshFormatChoices();
  void updateSelectionSummary();
  void refreshTargetDirectory();
  void startSelectedDownload();
  void refreshJobs();
  void refreshBrowserDownloads();
  QWidget *createJobCard(const MediaDownloadJob &job, QWidget *parent);
  QWidget *createGeneralJobCard(const GeneralDownloadJob &job, QWidget *parent);
  void loadThumbnail(const QUrl &url);
  void exportHistory(bool csv);
  void updateResponsiveLayout();
  void reflowChoiceGrids(int columns);
  bool hasActiveOrCompletedGeneralDownload(const QUrl &url) const;
  bool handleGeneralDownloadIfDirectFile(const QUrl &url);
  static void clearLayout(QLayout *layout);
  static QString formatBytes(qint64 bytes);
  void openMediaDownload(const MediaDownloadJob &job);
  void openGeneralDownload(const GeneralDownloadJob &job);
  void openWithSystemApplication(const QString &path);

  MediaDownloadService *service_ = nullptr;
  BrowserProfileService *profileService_ = nullptr;
  GeneralDownloadManager *generalDownloads_ = nullptr;
  QLineEdit *urlInput_ = nullptr;
  QPushButton *analyzeButton_ = nullptr;
  QPushButton *cancelAnalysisButton_ = nullptr;
  QLabel *statusLabel_ = nullptr;
  QProgressBar *analysisProgress_ = nullptr;
  QHBoxLayout *viewportLayout_ = nullptr;
  QWidget *pageColumn_ = nullptr;
  QGridLayout *sourceGrid_ = nullptr;
  QGridLayout *summaryGrid_ = nullptr;
  QGridLayout *advancedLayout_ = nullptr;
  QGridLayout *audioFormatChoicesLayout_ = nullptr;
  QWidget *analysisCard_ = nullptr;
  QWidget *analysisOptions_ = nullptr;
  QWidget *summaryText_ = nullptr;
  QLabel *thumbnailLabel_ = nullptr;
  QLabel *titleLabel_ = nullptr;
  QLabel *detailsLabel_ = nullptr;
  QPushButton *videoModeButton_ = nullptr;
  QPushButton *audioModeButton_ = nullptr;
  QComboBox *modeBox_ = nullptr;
  QComboBox *formatBox_ = nullptr;
  QLabel *formatHeading_ = nullptr;
  QWidget *formatChoices_ = nullptr;
  QGridLayout *formatChoicesLayout_ = nullptr;
  QButtonGroup *formatButtonGroup_ = nullptr;
  QComboBox *moreAudioFormats_ = nullptr;
  QLabel *detailsFormatLabel_ = nullptr;
  QLabel *sectionLabel_ = nullptr;
  QLabel *playlistActionLabel_ = nullptr;
  QComboBox *playlistActionBox_ = nullptr;
  QWidget *advancedOptions_ = nullptr;
  QPushButton *advancedToggle_ = nullptr;
  QLabel *selectionSummary_ = nullptr;
  QLabel *targetNameLabel_ = nullptr;
  QLabel *targetPathLabel_ = nullptr;
  QCheckBox *subtitlesBox_ = nullptr;
  QSpinBox *sectionStartBox_ = nullptr;
  QSpinBox *sectionEndBox_ = nullptr;
  QCheckBox *playlistBox_ = nullptr;
  QSpinBox *playlistStartBox_ = nullptr;
  QSpinBox *playlistEndBox_ = nullptr;
  QPushButton *downloadButton_ = nullptr;
  QVBoxLayout *activeJobsLayout_ = nullptr;
  QVBoxLayout *historyJobsLayout_ = nullptr;
  QVBoxLayout *browserDownloadsLayout_ = nullptr;
  QWidget *browserDownloadsCard_ = nullptr;
  QWidget *activeEmptyLabel_ = nullptr;
  QWidget *historyEmptyLabel_ = nullptr;
  QWidget *browserEmptyLabel_ = nullptr;
  QToolButton *exportButton_ = nullptr;
  QNetworkAccessManager *thumbnailNetwork_ = nullptr;
  QNetworkReply *thumbnailReply_ = nullptr;
  MediaAnalysisResult analysis_;
  bool sourceScoped_ = false;
  QUrl pendingSourceAnalysis_;
  QUrl deferredSourceAnalysis_;
};
