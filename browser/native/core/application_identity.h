#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QString>

namespace dalinira::application_identity {

inline constexpr auto kApplicationName = "DaliNiraBrowser";
inline constexpr auto kDisplayName = "DaliNira";
inline constexpr auto kOrganizationName = "DaliNira";
inline constexpr auto kDesktopFileName = "dalinira";
inline constexpr auto kStartupWmClass = "DaliNiraBrowser";

void apply();

// The directory of the running executable, symlinks resolved. Packages start
// DaliNira through /usr/bin/dalinira-browser -> ../lib/dalinira-browser/, and
// Qt's applicationDirPath() names the directory the program was started from
// (/usr/bin), where none of DaliNira's files are. Use this for files installed
// next to the executable.
inline QString applicationDirectory() {
  const QString executable = QFileInfo(QStringLiteral("/proc/self/exe")).canonicalFilePath();
  if (!executable.isEmpty()) return QFileInfo(executable).absolutePath();
  return QCoreApplication::applicationDirPath();
}

// XDG icon theme name for Linux PulseAudio / PipeWire audio stream metadata.
// PulseAudioQt (KDE Plasma), GNOME Settings, and pavucontrol validate
// `application.icon_name` with icon-theme lookups (`QIcon::hasThemeIcon` /
// GtkIconTheme), which reject raw filesystem paths and fall back to the
// underlying process binary name ("firefox"). Always report the XDG theme name
// "dalinira" matching dalinira.desktop and icons/hicolor/*/apps/dalinira.png.
inline QString audioIconName() {
  return QString::fromLatin1(kDesktopFileName);
}

inline QString pulseAudioPropertiesValue() {
  return QStringLiteral("application.name=\"%1\" application.id=\"%2\" application.icon_name=\"%3\"")
      .arg(QString::fromLatin1(kDisplayName), QString::fromLatin1(kDesktopFileName), audioIconName());
}

inline QString pipeWirePropertiesValue() {
  return QStringLiteral("{ application.name=\"%1\" application.id=\"%2\" application.icon-name=\"%3\" }")
      .arg(QString::fromLatin1(kDisplayName), QString::fromLatin1(kDesktopFileName), audioIconName());
}

}  // namespace dalinira::application_identity
