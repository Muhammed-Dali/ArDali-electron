#pragma once

#include <QDate>
#include <QHash>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>

// Privacy-preserving local store for genuine Gecko Enhanced Tracking Protection
// (ETP) blocking events.
//
// Guarantees:
//  - Persists ONLY daily UTC aggregate counts by ETP category and registrable
//    site hostname (never full URLs, paths, query strings, or visit timestamps).
//  - Never persists private-window events (privateMode == true is a no-op).
//  - Bounded retention (90 days) and bounded per-day site entries (200 sites).
//  - Owner-only permissions (0600) with atomic QSaveFile writes.
//  - reset() removes ONLY tracker-stats.json (never touches history, cookies,
//    site data, extensions, or passwords).
class TrackerStatsStore final : public QObject {
  Q_OBJECT

 public:
  static constexpr int kRetentionDays = 90;
  static constexpr int kMaxSitesPerDay = 200;

  struct CategoryCounts {
    qint64 trackers = 0;
    qint64 trackingCookies = 0;
    qint64 socialTrackers = 0;
    qint64 cryptominers = 0;
    qint64 fingerprinters = 0;

    qint64 total() const {
      return trackers + trackingCookies + socialTrackers + cryptominers + fingerprinters;
    }
    void add(const CategoryCounts &other) {
      trackers += other.trackers;
      trackingCookies += other.trackingCookies;
      socialTrackers += other.socialTrackers;
      cryptominers += other.cryptominers;
      fingerprinters += other.fingerprinters;
    }
  };

  struct SiteCount {
    QString site;
    qint64 count = 0;
  };

  struct DailyPoint {
    QDate date;
    qint64 total = 0;
  };

  struct Summary {
    qint64 totalAllTime = 0;
    qint64 today = 0;
    qint64 last7Days = 0;
    qint64 last30Days = 0;
    CategoryCounts last30DaysByCategory;
    CategoryCounts allTimeByCategory;
    QList<DailyPoint> last7Daily;
    QList<SiteCount> topSites30Days;

    bool hasAnyData() const { return totalAllTime > 0; }
  };

  explicit TrackerStatsStore(const QString &dataDirectory, bool privateMode = false, QObject *parent = nullptr);

  static bool isValidCategory(const QString &category);

  // Records a genuine Gecko ETP block event. Returns false if rejected
  // (private mode, invalid category, non-positive/excessive count).
  bool record(const QString &siteHost, const QString &category, int count = 1,
              const QDate &dateUtc = QDate::currentDate());

  Summary summary(const QDate &todayUtc = QDate::currentDate()) const;
  QString filePath() const { return filePath_; }

  // Deletes ONLY tracker-stats.json and clears in-memory aggregates.
  bool reset();

 signals:
  void statsChanged();

 private:
  struct DayBucket {
    CategoryCounts counts;
    QHash<QString, qint64> sites;
  };

  void load();
  bool save() const;
  bool pruneOlderThan(const QDate &todayUtc);
  static void boundSites(QHash<QString, qint64> &sites);

  QString filePath_;
  bool privateMode_ = false;
  QMap<QDate, DayBucket> days_;
};
