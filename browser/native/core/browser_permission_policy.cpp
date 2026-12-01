#include "browser_permission_policy.h"
#include "i18n/i18n.h"

namespace BrowserPermissionPolicy {

QString featureName(SitePermission::PermissionType type) {
  using Type = SitePermission::PermissionType;
  switch (type) {
    case Type::Geolocation: return I18n::text(QStringLiteral("permission.name_location"));
    case Type::MediaAudioCapture: return I18n::text(QStringLiteral("permission.name_microphone"));
    case Type::MediaVideoCapture: return I18n::text(QStringLiteral("permission.name_camera"));
    case Type::MediaAudioVideoCapture: return I18n::text(QStringLiteral("permission.name_camera_microphone"));
    case Type::MouseLock: return I18n::text(QStringLiteral("permission.name_pointer_lock"));
    case Type::DesktopVideoCapture: return I18n::text(QStringLiteral("permission.name_screen_sharing"));
    case Type::DesktopAudioVideoCapture: return I18n::text(QStringLiteral("permission.name_screen_audio_sharing"));
    case Type::Notifications: return I18n::text(QStringLiteral("permission.name_notifications"));
    case Type::ClipboardReadWrite: return I18n::text(QStringLiteral("permission.name_clipboard"));
    case Type::LocalFontsAccess: return I18n::text(QStringLiteral("permission.name_local_fonts"));
    case Type::Unsupported: break;
  }
  return I18n::text(QStringLiteral("permission.name_site_feature"));
}

}  // namespace BrowserPermissionPolicy
