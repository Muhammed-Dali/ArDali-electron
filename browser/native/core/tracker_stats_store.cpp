#include "core/tracker_stats_store.h"
#include "core/site_protection_settings.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>

namespace {

constexpr int kSchemaVersion = 1;
constexpr int kMaxSingleRecordCount = 1000;
constexpr qint64 kMaxFileSizeBytes = 2 * 1024 * 1024;  // 2 MiB hard read cap

qint64 nonNegInt(const QJsonValue &val) {
  if (!val.isDouble()) return 0;
  const qint64 n = val.toInteger(0);
  return n > 0 ? n : 0;
}

}  // namespace

TrackerStatsStore::TrackerStatsStore(const QString &dataDirectory, bool privateMode, QObject *parent)
    : QObject(parent),
      filePath_(privateMode || dataDirectory.isEmpty()
                    ? QString()
                    : QDir(dataDirectory).filePath(QStringLiteral("tracker-stats.json"))),
      privateMode_(privateMode) {
  if (!privateMode_ && !filePath_.isEmpty()) {
    load();
  }
}

bool TrackerStatsStore::isValidCategory(const QString &category) {
  return category == QLatin1String("trackers") ||
         category == QLatin1String("trackingCookies") ||
         category == QLatin1String("socialTrackers") ||
         category == QLatin1String("cryptominers") ||
         category == QLatin1String("fingerprinters");
}

bool TrackerStatsStore::record(const QString &siteHost, const QString &category, int count, const QDate &dateUtc) {
  if (privateMode_) return false;
  if (!isValidCategory(category) || count <= 0 || count > kMaxSingleRecordCount || !dateUtc.isValid()) return false;

  DayBucket &bucket = days_[dateUtc];
  if (category == QLatin1String("trackers")) bucket.counts.trackers += count;
  else if (category == QLatin1String("trackingCookies")) bucket.counts.trackingCookies += count;
  else if (category == QLatin1String("socialTrackers")) bucket.counts.socialTrackers += count;
  else if (category == QLatin1String("cryptominers")) bucket.counts.cryptominers += count;
  else if (category == QLatin1String("fingerprinters")) bucket.counts.fingerprinters += count;

  const QString cleanSite = SiteProtectionSettings::normalizeSiteHost(siteHost);
  if (!cleanSite.isEmpty()) {
    bucket.sites[cleanSite] += count;
    if (bucket.sites.size() > kMaxSitesPerDay) boundSites(bucket.sites);
  }

  pruneOlderThan(dateUtc);
  save();
  emit statsChanged();
  return true;
}

TrackerStatsStore::Summary TrackerStatsStore::summary(const QDate &todayUtc) const {
  Summary out;
  if (privateMode_ || !todayUtc.isValid()) return out;

  const QDate cutoff7 = todayUtc.addDays(-6);    // 7 calendar days inclusive of today
  const QDate cutoff30 = todayUtc.addDays(-29);  // 30 calendar days inclusive of today
  QHash<QString, qint64> siteTotals30;

  for (auto it = days_.cbegin(); it != days_.cend(); ++it) {
    const QDate &d = it.key();
    if (!d.isValid() || d > todayUtc) continue;
    const DayBucket &b = it.value();
    const qint64 dayTotal = b.counts.total();
    out.totalAllTime += dayTotal;
    out.allTimeByCategory.add(b.counts);
    if (d == todayUtc) out.today += dayTotal;
    if (d >= cutoff7) out.last7Days += dayTotal;
    if (d >= cutoff30) {
      out.last30Days += dayTotal;
      out.last30DaysByCategory.add(b.counts);
      for (auto sit = b.sites.cbegin(); sit != b.sites.cend(); ++sit) {
        if (sit.value() > 0) siteTotals30[sit.key()] += sit.value();
      }
    }
  }

  for (int offset = 6; offset >= 0; --offset) {
    const QDate d = todayUtc.addDays(-offset);
    const auto it = days_.constFind(d);
    out.last7Daily.append({d, it != days_.cend() ? it.value().counts.total() : 0});
  }

  out.topSites30Days.reserve(siteTotals30.size());
  for (auto it = siteTotals30.cbegin(); it != siteTotals30.cend(); ++it) {
    out.topSites30Days.append({it.key(), it.value()});
  }
  std::sort(out.topSites30Days.begin(), out.topSites30Days.end(), [](const SiteCount &a, const SiteCount &b) {
    if (a.count != b.count) return a.count > b.count;
    return a.site < b.site;
  });
  if (out.topSites30Days.size() > 25) out.topSites30Days.resize(25);
  return out;
}

bool TrackerStatsStore::reset() {
  if (privateMode_) return false;
  days_.clear();
  bool ok = true;
  if (!filePath_.isEmpty() && QFileInfo::exists(filePath_)) {
    ok = QFile::remove(filePath_);
  }
  emit statsChanged();
  return ok;
}

void TrackerStatsStore::load() {
  days_.clear();
  if (filePath_.isEmpty()) return;
  const QFileInfo info(filePath_);
  if (!info.exists() || info.isSymLink() || !info.isFile() || info.size() > kMaxFileSizeBytes) return;

  QFile file(filePath_);
  if (!file.open(QIODevice::ReadOnly)) return;
  const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
  if (!doc.isObject()) return;
  const QJsonObject root = doc.object();
  if (root.value(QStringLiteral("version")).toInt() != kSchemaVersion) return;

  const QJsonObject daysObj = root.value(QStringLiteral("days")).toObject();
  for (auto it = daysObj.constBegin(); it != daysObj.constEnd(); ++it) {
    const QDate date = QDate::fromString(it.key(), Qt::ISODate);
    if (!date.isValid() || !it.value().isObject()) continue;
    const QJsonObject entry = it.value().toObject();
    DayBucket bucket;
    bucket.counts.trackers = nonNegInt(entry.value(QStringLiteral("trackers")));
    bucket.counts.trackingCookies = nonNegInt(entry.value(QStringLiteral("trackingCookies")));
    bucket.counts.socialTrackers = nonNegInt(entry.value(QStringLiteral("socialTrackers")));
    bucket.counts.cryptominers = nonNegInt(entry.value(QStringLiteral("cryptominers")));
    bucket.counts.fingerprinters = nonNegInt(entry.value(QStringLiteral("fingerprinters")));
    const QJsonObject sitesObj = entry.value(QStringLiteral("sites")).toObject();
    for (auto sit = sitesObj.constBegin(); sit != sitesObj.constEnd(); ++sit) {
      const QString host = SiteProtectionSettings::normalizeSiteHost(sit.key());
      const qint64 cnt = nonNegInt(sit.value());
      if (!host.isEmpty() && cnt > 0) bucket.sites.insert(host, cnt);
    }
    if (bucket.sites.size() > kMaxSitesPerDay) boundSites(bucket.sites);
    if (bucket.counts.total() > 0) days_.insert(date, bucket);
  }

  if (pruneOlderThan(QDate::currentDate())) {
    save();
  }
}

bool TrackerStatsStore::save() const {
  if (privateMode_ || filePath_.isEmpty()) return false;
  QDir().mkpath(QFileInfo(filePath_).absolutePath());
  QJsonObject daysObj;
  for (auto it = days_.cbegin(); it != days_.cend(); ++it) {
    const DayBucket &b = it.value();
    if (b.counts.total() <= 0) continue;
    QJsonObject entry{
        {QStringLiteral("trackers"), b.counts.trackers},
        {QStringLiteral("trackingCookies"), b.counts.trackingCookies},
        {QStringLiteral("socialTrackers"), b.counts.socialTrackers},
        {QStringLiteral("cryptominers"), b.counts.cryptominers},
        {QStringLiteral("fingerprinters"), b.counts.fingerprinters},
    };
    if (!b.sites.isEmpty()) {
      QJsonObject sitesObj;
      for (auto sit = b.sites.cbegin(); sit != b.sites.cend(); ++sit) {
        if (sit.value() > 0) sitesObj.insert(sit.key(), sit.value());
      }
      entry.insert(QStringLiteral("sites"), sitesObj);
    }
    daysObj.insert(it.key().toString(Qt::ISODate), entry);
  }
  const QJsonObject root{
      {QStringLiteral("version"), kSchemaVersion},
      {QStringLiteral("days"), daysObj},
  };
  QSaveFile out(filePath_);
  if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
  const QByteArray payload = QJsonDocument(root).toJson(QJsonDocument::Compact);
  if (out.write(payload) != payload.size()) {
    out.cancelWriting();
    return false;
  }
  if (!out.commit()) return false;
  QFile::setPermissions(filePath_, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  return true;
}

bool TrackerStatsStore::pruneOlderThan(const QDate &todayUtc) {
  if (!todayUtc.isValid()) return false;
  const QDate cutoff = todayUtc.addDays(-(kRetentionDays - 1));
  bool removed = false;
  for (auto it = days_.begin(); it != days_.end();) {
    if (it.key() < cutoff) {
      it = days_.erase(it);
      removed = true;
    } else {
      ++it;
    }
  }
  return removed;
}

void TrackerStatsStore::boundSites(QHash<QString, qint64> &sites) {
  if (sites.size() <= kMaxSitesPerDay) return;
  QList<SiteCount> list;
  list.reserve(sites.size());
  for (auto it = sites.cbegin(); it != sites.cend(); ++it) list.append({it.key(), it.value()});
  std::sort(list.begin(), list.end(), [](const SiteCount &a, const SiteCount &b) {
    if (a.count != b.count) return a.count > b.count;
    return a.site < b.site;
  });
  sites.clear();
  for (int i = 0; i < kMaxSitesPerDay && i < list.size(); ++i) {
    sites.insert(list.at(i).site, list.at(i).count);
  }
}
