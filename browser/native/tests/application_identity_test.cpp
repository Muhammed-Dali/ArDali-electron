#include "core/application_identity.h"

#include <QApplication>
#include <QFile>
#include <QGuiApplication>
#include <QFileInfo>
#include <QImage>

#include <cassert>
#include <iostream>

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  assert(QCoreApplication::applicationName() == QStringLiteral("DaliNiraBrowser"));
  assert(QCoreApplication::organizationName() == QStringLiteral("DaliNira"));
  assert(QGuiApplication::applicationDisplayName() == QStringLiteral("DaliNira"));
  assert(QGuiApplication::desktopFileName() == QStringLiteral("dalinira"));

  QFile desktop(QStringLiteral(DALINIRA_DESKTOP_FILE));
  assert(desktop.open(QIODevice::ReadOnly));
  const QByteArray entry = desktop.readAll();
  assert(entry.contains("Name=DaliNira\n"));
  assert(entry.contains("StartupWMClass=DaliNiraBrowser\n"));
  assert(entry.contains("StartupNotify=true\n"));
  assert(entry.contains("Icon=dalinira\n"));
  QFile buildDesktop(QStringLiteral(DALINIRA_BUILD_DESKTOP_FILE));
  assert(buildDesktop.open(QIODevice::ReadOnly));
  const QByteArray buildEntry = buildDesktop.readAll();
  const QString iconPath = QStringLiteral(DALINIRA_BUILD_DESKTOP_ICON);
  assert(QFileInfo(iconPath).isAbsolute() && QFile::exists(iconPath));
  assert(buildEntry.contains("Icon=" + iconPath.toUtf8() + "\n"));
  assert(!buildEntry.contains("Icon=dalinira\n"));
  QImage currentLogo(iconPath);
  assert(!currentLogo.isNull() && currentLogo.size() == QSize(128, 128));
  // Only the build preview's icon lookup differs from the installable entry.
  QByteArray normalized = buildEntry;
  normalized.replace("Icon=" + iconPath.toUtf8() + "\n", "Icon=dalinira\n");
  assert(normalized == entry);
  std::cout << "Installed desktop identity preserved; build launcher resolves current DN artwork without theme lookup: ok\n";
  return 0;
}
