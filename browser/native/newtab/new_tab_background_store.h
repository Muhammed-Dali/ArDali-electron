#pragma once

#include <QString>
#include <QVector>

class NewTabBackgroundStore final {
 public:
  enum class ImportError { None, UnsupportedFormat, InvalidImage, FileTooLarge, UnsafeDimensions, StorageFailure };

  struct ImportResult {
    ImportError error = ImportError::None;
    QString message;
    QString imageId;  // Non-empty for gallery imports ("user-<hex>")
    bool ok() const { return error == ImportError::None; }
  };

  struct GalleryImage {
    QString id;           // "user-<12hex>"
    QString name;         // Original base filename (sanitized)
    QString imagePath;    // Full-size locally stored image path
    QString thumbnailPath; // Lightweight JPEG preview path
  };

  explicit NewTabBackgroundStore(const QString &profileDataDirectory);

  // Legacy single managed image API (preserved for compatibility).
  ImportResult importImage(const QString &sourcePath);
  bool removeManagedImage();
  bool hasValidManagedImage() const;
  QString managedImagePath() const;
  QString thumbnailPath() const;

  // Multi-image "Kendi Görsellerim" gallery API (profile-local, atomic, bounded).
  ImportResult importGalleryImage(const QString &sourcePath);
  ImportResult replaceGalleryImage(const QString &imageId, const QString &sourcePath);
  bool removeGalleryImage(const QString &imageId);
  QVector<GalleryImage> listGalleryImages() const;
  bool hasValidGalleryImage(const QString &imageId) const;
  QString galleryImagePath(const QString &imageId) const;
  QString galleryThumbnailPath(const QString &imageId) const;
  static bool isValidGalleryImageId(const QString &imageId);

 private:
  bool writeImageAtomically(const QString &path, const class QImage &image, const char *format, int quality = -1) const;
  ImportResult decodeSourceImage(const QString &sourcePath, class QImage *fullOut, class QImage *thumbOut) const;
  QString galleryDirectory() const;
  QString galleryIndexPath() const;
  void saveGalleryIndex(const QVector<GalleryImage> &entries) const;

  QString directory_;
};
