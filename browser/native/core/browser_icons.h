#pragma once

#include <QColor>
#include <QIcon>

enum class BrowserIcon {
  Startup,
  Home,
  Appearance,
  Performance,
  Content,
  Privacy,
  LangPassword,
  Search,
  Password,
  Bookmark,
  Download,
  WebAppInstall,
  WebAppOpen,
  Language,
  Translate,
  Accessibility,
  Settings,
  Reset,
  Info,
  NewTab,
  Window,
  Incognito,
  History,
  Zoom,
  Print,
  Save,
  Tools,
  Pulse,  // song recognition (DaliNira Pulse)
  Help,
  Exit,
  Folder,
  Brush,
  Trash,
  Grid,
  Clock,
  Cards,
  Video,
  Music,
  Play,
  Clipboard,
  More,
  Close,
  Audio,
  Memory,
  Location,
  Camera,
  Microphone,
  Notification,
  Cookie,
  Javascript,
  Image,
  Popup,
  ChevronRight,
  ChevronUp,
  ChevronDown,
  Fonts,
  Mouse,
  Pdf,
  LocationSlash,
  CameraSlash,
  MicrophoneSlash,
  NotificationSlash,
  ArrowLeft,
  ArrowRight,
  Reload,
  Stop,
  JavascriptSlash,
  ImageSlash,
  PopupSlash,
  ProtectedContent,
  InsecureContent,
  SiteData,
  JsOptimize,
  Fullscreen,
  Tune,
  FindInPage,
  Mail,
  Keyboard,
  BookmarkFilled,
  BookmarkAdd,
  BookmarkEdit,
  BookmarksLibrary,
  BookmarksToolbar,
  BookmarksMenu,
  BookmarksOther,
  Tags,
  FolderOpen,
  BookmarksImport,
  BookmarksExport,
  BookmarksBackup,
  BookmarksOrganize,
  Website,
  Pause
};

namespace BrowserIcons {
QIcon icon(BrowserIcon id);
QIcon bookmarkIcon(bool saved);
// Explicit dark surfaces (such as the Library) retain readable icon contrast.
QIcon darkIcon(BrowserIcon id);
// Same icon drawn in caller-chosen colours, for surfaces that follow the light
// theme (icon() is tuned for the dark toolbar).
QIcon tintedIcon(BrowserIcon id, const QColor &normal, const QColor &active, const QColor &disabled);
QIcon backIcon();
QIcon forwardIcon();
QIcon reloadIcon();
QIcon stopIcon();
QIcon appIcon();
QIcon incognitoIcon();
QIcon youtubeIcon();
QIcon youtubeMusicIcon();
QIcon searchEngineIcon(const QString &engineName);
QIcon combinedMediaCaptureIcon();
QIcon geckoIcon();
QString resourcePath(BrowserIcon id);
}  // namespace BrowserIcons
