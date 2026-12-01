#include "core/font_visibility_support.h"

#include <QTemporaryDir>

#include <iostream>

using dalinira::core::geckoFontVisibilitySupported;

namespace {
int failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n"; ++failures; } } while (0)

bool supported(QTemporaryDir &dir, const char *name, const QByteArray &content) {
  const QString path = dir.filePath(QString::fromLatin1(name));
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly)) { std::cerr << "cannot write fixture\n"; ++failures; return false; }
  file.write(content);
  file.close();
  return geckoFontVisibilitySupported(path);
}
}  // namespace

int main() {
  QTemporaryDir dir;
  if (!dir.isValid()) return 2;
  CHECK(supported(dir, "ubuntu", "NAME=\"Ubuntu\"\nVERSION_ID=\"22.04\"\nID=ubuntu\nID_LIKE=debian\n"));
  CHECK(supported(dir, "fedora", "NAME=\"Fedora Linux\"\nID=fedora\nVERSION_ID=40\n"));
  CHECK(supported(dir, "ubuntu-first", "ID=ubuntu\n"));
  CHECK(!supported(dir, "cachyos", "NAME=\"CachyOS Linux\"\nPRETTY_NAME=\"CachyOS\"\nID=cachyos\nID_LIKE=\"arch\"\n"));
  CHECK(!supported(dir, "arch", "NAME=\"Arch Linux\"\nID=arch\n"));
  // Only ID counts: ID_LIKE and a name mentioning Ubuntu do not.
  CHECK(!supported(dir, "mint", "NAME=\"Linux Mint\"\nID=linuxmint\nID_LIKE=\"ubuntu debian\"\nUBUNTU_CODENAME=jammy\n"));
  // Gecko's test is a plain prefix match on an unquoted value; a quoted one is not seen.
  CHECK(!supported(dir, "quoted", "ID=\"fedora\"\n"));
  CHECK(!supported(dir, "empty", ""));
  CHECK(!geckoFontVisibilitySupported(dir.filePath(QStringLiteral("missing"))));
  if (failures) return 1;
  std::cout << "font visibility support: ok\n";
  return 0;
}
