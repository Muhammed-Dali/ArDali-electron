#include "tab_manager.h"
#include "session_store.h"

#include <QApplication>
#include <QPixmap>
#include <QTemporaryDir>

#include "engine/engine_view.h"
#include "desktop_tabs/tab_lifecycle_adapter.h"

#include <iostream>

int main(int argc, char *argv[]) {
  QApplication app(argc, argv);
  QObject mainOwner;
  QObject detachedOwner;
  // Engine pages: the tab's content is the engine view itself.
  dalinira::engine::EngineView first;
  dalinira::engine::EngineView second;

  TabManager manager;
  const auto firstId = manager.registerEngineTab(&first, &mainOwner, false, "First");
  const auto secondId = manager.registerEngineTab(&second, &mainOwner, false, "Second");
  if (firstId.isNull() || secondId.isNull() || !manager.activate(secondId)) return 1;
  if (!manager.transfer(firstId, &detachedOwner, true)) return 1;
  if (manager.record(firstId)->content != &first || !manager.record(firstId)->detached ||
      !manager.record(firstId)->lifecycle) return 1;
  manager.updateUrl(secondId, QUrl("https://example.com/session"));
  manager.updateTitle(secondId, "Session tab");
  if (!manager.markRendererCrashed(secondId, 2, 137) || !manager.record(secondId)->rendererCrashed) return 1;
  if (!manager.reorder(&mainOwner, {secondId})) return 1;
  QString reason;
  if (!manager.validate(&reason)) {
    std::cerr << reason.toStdString() << '\n';
    return 1;
  }
  QTemporaryDir directory;
  SessionStore sessions(directory.path() + "/tabs.session.json");
  if (!sessions.save(manager, &mainOwner)) return 1;
  const QVector<SavedTab> restored = sessions.load();
  if (restored.size() != 1 || restored.front().url != QUrl(QStringLiteral("https://example.com/session"))) return 1;
  // The disposable Web Audio runtime fixture must not be restored on normal startup.
  manager.updateUrl(secondId, QUrl(QStringLiteral("http://127.0.0.1:18766/")));
  if (!sessions.save(manager, &mainOwner) || !sessions.load().isEmpty()) return 1;
  // Test icon persistence and protection against null icon signals
  QPixmap pixmap(16, 16);
  pixmap.fill(Qt::blue);
  const QIcon testIcon(pixmap);
  if (testIcon.isNull()) {
    std::cerr << "test icon fixture is null\n";
    return 1;
  }
  manager.updateIcon(firstId, testIcon);
  if (manager.record(firstId)->icon.isNull()) {
    std::cerr << "icon update failed to store valid icon\n";
    return 1;
  }
  // Sending a null icon signal must NOT erase the stored favicon
  manager.updateIcon(firstId, QIcon());
  if (manager.record(firstId)->icon.isNull()) {
    std::cerr << "null icon signal wiped stored favicon\n";
    return 1;
  }

  // Test removing the last remaining tab for an owner
  if (!manager.remove(secondId)) return 1;
  if (!manager.recordsFor(&mainOwner).isEmpty() || !manager.activeFor(&mainOwner).isNull()) return 1;
  if (!manager.reorder(&mainOwner, {})) return 1;
  if (!manager.validate(&reason)) {
    std::cerr << reason.toStdString() << '\n';
    return 1;
  }
  if (!sessions.save(manager, &mainOwner) || !sessions.load().isEmpty()) return 1;

  std::cout << "tab manager ownership invariants: ok\n";
  std::cout << "tab manager icon persistence: ok\n";
  std::cout << "tab manager empty owner invariants: ok\n";
  return 0;
}
