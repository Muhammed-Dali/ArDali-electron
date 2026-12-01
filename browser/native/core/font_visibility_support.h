#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>

namespace dalinira::core {

// Gecko's Linux font-list protection (layout.css.font-visibility.*,
// FontVisibilityBaseSystem/LangPack) knows a base-system font list for Ubuntu
// and Fedora only. Gecko 153 ESR decides this in
// GfxInfoBase::GetFontVisibilityDetermination, which reads /etc/os-release
// and takes the first line that starts with "ID=ubuntu" or "ID=fedora"
// (a plain prefix match: a quoted value does not match). On any other
// distribution every installed font stays visible to sites. This mirrors that
// test; `path` exists for tests.
inline bool geckoFontVisibilitySupported(const QString &path = QStringLiteral("/etc/os-release")) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
  for (int lines = 0; lines < 256 && !file.atEnd(); ++lines) {
    const QByteArray line = file.readLine(512);
    if (line.startsWith("ID=ubuntu") || line.startsWith("ID=fedora")) return true;
  }
  return false;
}

}  // namespace dalinira::core
