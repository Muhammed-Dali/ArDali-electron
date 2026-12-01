#include "new_tab_background_store.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>
#include <algorithm>
#include "i18n/i18n.h"

namespace {
constexpr qint64 kMaximumSourceBytes = 25 * 1024 * 1024;
constexpr qint64 kMaximumPixels = 50'000'000;
constexpr int kMaximumDimension = 12'000;
constexpr int kStoredWidth = 3840;
constexpr int kStoredHeight = 2160;
constexpr int kThumbnailWidth = 480;
constexpr int kThumbnailHeight = 270;
constexpr int kMaxGalleryImages = 12;

bool isSupportedFormat(const QByteArray &format) {
  const QByteArray normalized = format.toLower();
  return normalized == "png" || normalized == "jpg" || normalized == "jpeg" || normalized == "webp";
}

bool isValidImagePair(const QString &imagePath, const QString &thumbPath) {
  if (!QFileInfo::exists(imagePath) || !QFileInfo::exists(thumbPath)) return false;
  QImageReader reader(imagePath);
  QImageReader thumbnailReader(thumbPath);
  const QSize size = reader.size();
  return isSupportedFormat(reader.format()) && thumbnailReader.format().toLower() == "jpeg"
      && size.isValid()
      && size.width() <= kMaximumDimension && size.height() <= kMaximumDimension
      && static_cast<qint64>(size.width()) * size.height() <= kMaximumPixels
      && reader.canRead() && thumbnailReader.canRead();
}
}  // namespace

NewTabBackgroundStore::NewTabBackgroundStore(const QString &profileDataDirectory)
    : directory_(QDir(profileDataDirectory).filePath(QStringLiteral("new-tab-backgrounds"))) {
  QDir().mkpath(directory_);
  QFile::setPermissions(directory_, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

bool NewTabBackgroundStore::isValidGalleryImageId(const QString &imageId) {
  static const QRegularExpression re(QStringLiteral("\\Auser-[a-f0-9]{12}\\z"));
  return re.match(imageId).hasMatch();
}

QString NewTabBackgroundStore::galleryDirectory() const {
  return QDir(directory_).filePath(QStringLiteral("gallery"));
}

QString NewTabBackgroundStore::galleryIndexPath() const {
  return QDir(galleryDirectory()).filePath(QStringLiteral("index.json"));
}

QString NewTabBackgroundStore::galleryImagePath(const QString &imageId) const {
  if (!isValidGalleryImageId(imageId)) return {};
  return QDir(galleryDirectory()).filePath(imageId + QStringLiteral(".jpg"));
}

QString NewTabBackgroundStore::galleryThumbnailPath(const QString &imageId) const {
  if (!isValidGalleryImageId(imageId)) return {};
  return QDir(galleryDirectory()).filePath(imageId + QStringLiteral(".thumb.jpg"));
}

NewTabBackgroundStore::ImportResult NewTabBackgroundStore::decodeSourceImage(
    const QString &sourcePath, QImage *fullOut, QImage *thumbOut) const {
  const QFileInfo source(sourcePath);
  if (!source.isFile() || !source.isReadable())
    return {ImportError::InvalidImage, I18n::text(QStringLiteral("newtab.bg_unreadable"))};
  if (source.size() > kMaximumSourceBytes)
    return {ImportError::FileTooLarge, I18n::text(QStringLiteral("newtab.bg_too_large"))};
  const QString suffix = source.suffix().toLower();
  if (suffix != QLatin1String("png") && suffix != QLatin1String("jpg")
      && suffix != QLatin1String("jpeg") && suffix != QLatin1String("webp"))
    return {ImportError::UnsupportedFormat, I18n::text(QStringLiteral("newtab.bg_formats"))};

  QImageReader reader(source.absoluteFilePath());
  reader.setDecideFormatFromContent(true);
  reader.setAutoTransform(true);
  const QByteArray detectedFormat = reader.format();
  if (!isSupportedFormat(detectedFormat))
    return {ImportError::UnsupportedFormat, I18n::text(QStringLiteral("newtab.bg_real_format_unsupported"))};
  const QSize sourceSize = reader.size();
  if (!sourceSize.isValid() || sourceSize.width() > kMaximumDimension || sourceSize.height() > kMaximumDimension
      || static_cast<qint64>(sourceSize.width()) * sourceSize.height() > kMaximumPixels)
    return {ImportError::UnsafeDimensions, I18n::text(QStringLiteral("newtab.bg_unsafe_dimensions"))};
  if (sourceSize.width() > kStoredWidth || sourceSize.height() > kStoredHeight)
    reader.setScaledSize(sourceSize.scaled(kStoredWidth, kStoredHeight, Qt::KeepAspectRatio));
  QImage image = reader.read();
  if (image.isNull()) return {ImportError::InvalidImage, I18n::text(QStringLiteral("newtab.bg_corrupt"))};
  image = image.convertToFormat(QImage::Format_ARGB32);
  const QImage thumbnail = image.scaled(kThumbnailWidth, kThumbnailHeight, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  if (fullOut) *fullOut = image;
  if (thumbOut) *thumbOut = thumbnail;
  return {};
}

NewTabBackgroundStore::ImportResult NewTabBackgroundStore::importImage(const QString &sourcePath) {
  QImage image;
  QImage thumbnail;
  const ImportResult decoded = decodeSourceImage(sourcePath, &image, &thumbnail);
  if (!decoded.ok()) return decoded;

  QDir().mkpath(directory_);
  const QString pendingImage = managedImagePath() + QStringLiteral(".pending");
  const QString pendingThumbnail = thumbnailPath() + QStringLiteral(".pending");
  QFile::remove(pendingImage);
  QFile::remove(pendingThumbnail);
  if (!writeImageAtomically(pendingImage, image, "PNG")
      || !writeImageAtomically(pendingThumbnail, thumbnail, "JPEG", 84)) {
    QFile::remove(pendingImage);
    QFile::remove(pendingThumbnail);
    return {ImportError::StorageFailure, I18n::text(QStringLiteral("newtab.bg_store_failed"))};
  }

  const QString imageBackup = managedImagePath() + QStringLiteral(".backup");
  const QString thumbnailBackup = thumbnailPath() + QStringLiteral(".backup");
  QFile::remove(imageBackup);
  QFile::remove(thumbnailBackup);
  const bool hadImage = QFileInfo::exists(managedImagePath());
  const bool hadThumbnail = QFileInfo::exists(thumbnailPath());
  const bool backedUpImage = !hadImage || QFile::rename(managedImagePath(), imageBackup);
  const bool backedUpThumbnail = !hadThumbnail || QFile::rename(thumbnailPath(), thumbnailBackup);
  if (!backedUpImage || !backedUpThumbnail) {
    if (backedUpImage && hadImage && QFileInfo::exists(imageBackup))
      QFile::rename(imageBackup, managedImagePath());
    if (backedUpThumbnail && hadThumbnail && QFileInfo::exists(thumbnailBackup))
      QFile::rename(thumbnailBackup, thumbnailPath());
    QFile::remove(pendingImage);
    QFile::remove(pendingThumbnail);
    return {ImportError::StorageFailure, I18n::text(QStringLiteral("newtab.bg_store_failed"))};
  }
  const bool installedImage = QFile::rename(pendingImage, managedImagePath());
  const bool installedThumbnail = installedImage
      && QFile::rename(pendingThumbnail, thumbnailPath());
  if (!installedThumbnail) {
    if (installedImage) QFile::remove(managedImagePath());
    if (installedThumbnail) QFile::remove(thumbnailPath());
    if (hadImage && QFileInfo::exists(imageBackup)) QFile::rename(imageBackup, managedImagePath());
    if (hadThumbnail && QFileInfo::exists(thumbnailBackup)) QFile::rename(thumbnailBackup, thumbnailPath());
    QFile::remove(pendingImage);
    QFile::remove(pendingThumbnail);
    return {ImportError::StorageFailure, I18n::text(QStringLiteral("newtab.bg_store_failed"))};
  }
  QFile::remove(imageBackup);
  QFile::remove(thumbnailBackup);
  return {};
}

bool NewTabBackgroundStore::removeManagedImage() {
  const bool imageRemoved = !QFileInfo::exists(managedImagePath()) || QFile::remove(managedImagePath());
  const bool thumbnailRemoved = !QFileInfo::exists(thumbnailPath()) || QFile::remove(thumbnailPath());
  return imageRemoved && thumbnailRemoved;
}

bool NewTabBackgroundStore::hasValidManagedImage() const {
  return isValidImagePair(managedImagePath(), thumbnailPath());
}

QString NewTabBackgroundStore::managedImagePath() const {
  return QDir(directory_).filePath(QStringLiteral("custom-background.png"));
}

QString NewTabBackgroundStore::thumbnailPath() const {
  return QDir(directory_).filePath(QStringLiteral("custom-background-thumbnail.jpg"));
}

void NewTabBackgroundStore::saveGalleryIndex(const QVector<GalleryImage> &entries) const {
  QDir().mkpath(galleryDirectory());
  QFile::setPermissions(galleryDirectory(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
  QJsonArray arr;
  for (const auto &entry : entries) {
    arr.append(QJsonObject{
        {QStringLiteral("id"), entry.id},
        {QStringLiteral("name"), entry.name},
    });
  }
  QSaveFile file(galleryIndexPath());
  if (file.open(QIODevice::WriteOnly)) {
    file.write(QJsonDocument(arr).toJson(QJsonDocument::Compact));
    if (file.commit()) {
      QFile::setPermissions(galleryIndexPath(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    }
  }
}

QVector<NewTabBackgroundStore::GalleryImage> NewTabBackgroundStore::listGalleryImages() const {
  QVector<GalleryImage> valid;
  QFile file(galleryIndexPath());
  if (!file.open(QIODevice::ReadOnly)) return valid;
  const QJsonArray arr = QJsonDocument::fromJson(file.readAll()).array();
  for (const QJsonValue &v : arr) {
    if (valid.size() >= kMaxGalleryImages) break;
    const QJsonObject o = v.toObject();
    const QString id = o.value(QStringLiteral("id")).toString();
    if (!isValidGalleryImageId(id)) continue;
    const QString imgPath = galleryImagePath(id);
    const QString thumbPath = galleryThumbnailPath(id);
    if (!isValidImagePair(imgPath, thumbPath)) continue;
    GalleryImage item;
    item.id = id;
    item.name = o.value(QStringLiteral("name")).toString().trimmed().left(48);
    if (item.name.isEmpty()) item.name = id;
    item.imagePath = imgPath;
    item.thumbnailPath = thumbPath;
    valid.append(item);
  }
  return valid;
}

bool NewTabBackgroundStore::hasValidGalleryImage(const QString &imageId) const {
  if (!isValidGalleryImageId(imageId)) return false;
  return isValidImagePair(galleryImagePath(imageId), galleryThumbnailPath(imageId));
}

NewTabBackgroundStore::ImportResult NewTabBackgroundStore::importGalleryImage(const QString &sourcePath) {
  QVector<GalleryImage> entries = listGalleryImages();
  if (entries.size() >= kMaxGalleryImages) {
    return {ImportError::StorageFailure, I18n::text(QStringLiteral("newtab.bg_gallery_full"))};
  }
  QImage image;
  QImage thumbnail;
  const ImportResult decoded = decodeSourceImage(sourcePath, &image, &thumbnail);
  if (!decoded.ok()) return decoded;

  QDir().mkpath(galleryDirectory());
  QFile::setPermissions(galleryDirectory(), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
  const QString id = QStringLiteral("user-") + QUuid::createUuid().toString(QUuid::Id128).left(12).toLower();
  const QString imgPath = galleryImagePath(id);
  const QString thumbPath = galleryThumbnailPath(id);
  if (!writeImageAtomically(imgPath, image.convertToFormat(QImage::Format_RGB32), "JPEG", 86) ||
      !writeImageAtomically(thumbPath, thumbnail.convertToFormat(QImage::Format_RGB32), "JPEG", 80)) {
    QFile::remove(imgPath);
    QFile::remove(thumbPath);
    return {ImportError::StorageFailure, I18n::text(QStringLiteral("newtab.bg_store_failed"))};
  }
  GalleryImage entry;
  entry.id = id;
  entry.name = QFileInfo(sourcePath).completeBaseName().trimmed().left(48);
  if (entry.name.isEmpty()) entry.name = id;
  entry.imagePath = imgPath;
  entry.thumbnailPath = thumbPath;
  entries.prepend(entry);
  saveGalleryIndex(entries);
  return {ImportError::None, {}, id};
}

NewTabBackgroundStore::ImportResult NewTabBackgroundStore::replaceGalleryImage(
    const QString &imageId, const QString &sourcePath) {
  if (!isValidGalleryImageId(imageId)) {
    return {ImportError::InvalidImage, I18n::text(QStringLiteral("newtab.bg_unreadable"))};
  }
  QVector<GalleryImage> entries = listGalleryImages();
  int foundIndex = -1;
  for (int i = 0; i < entries.size(); ++i) {
    if (entries[i].id == imageId) {
      foundIndex = i;
      break;
    }
  }
  if (foundIndex < 0) return importGalleryImage(sourcePath);

  QImage image;
  QImage thumbnail;
  const ImportResult decoded = decodeSourceImage(sourcePath, &image, &thumbnail);
  if (!decoded.ok()) return decoded;

  const QString imgPath = galleryImagePath(imageId);
  const QString thumbPath = galleryThumbnailPath(imageId);
  if (!writeImageAtomically(imgPath, image.convertToFormat(QImage::Format_RGB32), "JPEG", 86) ||
      !writeImageAtomically(thumbPath, thumbnail.convertToFormat(QImage::Format_RGB32), "JPEG", 80)) {
    return {ImportError::StorageFailure, I18n::text(QStringLiteral("newtab.bg_store_failed"))};
  }
  const QString newName = QFileInfo(sourcePath).completeBaseName().trimmed().left(48);
  if (!newName.isEmpty()) entries[foundIndex].name = newName;
  saveGalleryIndex(entries);
  return {ImportError::None, {}, imageId};
}

bool NewTabBackgroundStore::removeGalleryImage(const QString &imageId) {
  if (!isValidGalleryImageId(imageId)) return false;
  QVector<GalleryImage> entries = listGalleryImages();
  const int before = entries.size();
  entries.erase(std::remove_if(entries.begin(), entries.end(),
                               [&imageId](const GalleryImage &g) { return g.id == imageId; }),
                entries.end());
  const bool imgRemoved = !QFileInfo::exists(galleryImagePath(imageId)) || QFile::remove(galleryImagePath(imageId));
  const bool thumbRemoved = !QFileInfo::exists(galleryThumbnailPath(imageId)) || QFile::remove(galleryThumbnailPath(imageId));
  if (entries.size() != before) saveGalleryIndex(entries);
  return imgRemoved && thumbRemoved;
}

bool NewTabBackgroundStore::writeImageAtomically(const QString &path, const QImage &image, const char *format, int quality) const {
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) return false;
  QImageWriter writer(&file, format);
  if (quality >= 0) writer.setQuality(quality);
  const bool ok = writer.write(image) && file.commit();
  if (ok) QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  return ok;
}
