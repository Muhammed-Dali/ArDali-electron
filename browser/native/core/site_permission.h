#pragma once

#include <QUrl>

// A site's permission for one capability, as DaliNira stores and shows it:
// the profile's per-site rules (customPermissions/<key>/allowed|denied in
// browser-preferences.ini) and the requests Gecko pages make. The type names
// follow the web capabilities they gate; values are persisted only through
// BrowserProfileService::permissionKeyFromType().
class SitePermission {
 public:
  enum class PermissionType {
    Unsupported,
    MediaAudioCapture,
    MediaVideoCapture,
    MediaAudioVideoCapture,
    DesktopVideoCapture,
    DesktopAudioVideoCapture,
    MouseLock,
    Notifications,
    Geolocation,
    ClipboardReadWrite,
    LocalFontsAccess,
  };
  enum class State { Invalid, Ask, Granted, Denied };

  SitePermission() = default;
  SitePermission(const QUrl &origin, PermissionType type, State state)
      : origin_(origin), type_(type), state_(state) {}

  QUrl origin() const { return origin_; }
  PermissionType permissionType() const { return type_; }
  State state() const { return state_; }
  bool isValid() const {
    return origin_.isValid() && type_ != PermissionType::Unsupported && state_ != State::Invalid;
  }

 private:
  QUrl origin_;
  PermissionType type_ = PermissionType::Unsupported;
  State state_ = State::Invalid;
};
