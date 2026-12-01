#include <QApplication>
#include <QEvent>
#include <QSettings>
#include <QProcess>
#include <QWindow>
#include <QTemporaryDir>
#include <iostream>
#include "browser_window.h"
#include "recording_engine_backend.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "layout/browser_layout.h"
#include "session/session_store.h"
#define CHECK(c) do { if (!(c)) { std::cerr << "FAIL line " << __LINE__ << ": " << #c << '\n'; return 1; } } while(false)
class WindowSequence final : public QObject {
 public:
  QStringList shown;
  QList<QWindow *> nativeShown;
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type()==QEvent::Show) {
      if (auto *native=qobject_cast<QWindow *>(object); native && native->isTopLevel())
        nativeShown.append(native);
      auto *w=qobject_cast<QWidget *>(object);
      if(w && w->isWindow()) {
        const auto name=QString::fromLatin1(w->metaObject()->className())+":"+w->objectName();
        shown.append(name); std::cout << "SHOW " << name.toStdString() << '\n';
      }
    }
    return false;
  }
};
static void settle() { for(int i=0;i<5;i++) QApplication::processEvents(); }
int main(int argc,char **argv) {
  QApplication app(argc,argv);
  app.setOrganizationName("DaliNiraTest"); app.setApplicationName("StartupLifecycle");
  app.setQuitOnLastWindowClosed(false);
  if (!app.arguments().contains(QStringLiteral("--child"))) {
    for (int process=0; process<3; ++process) {
      QProcess child;
      child.setProcessChannelMode(QProcess::ForwardedChannels);
      child.start(app.applicationFilePath(), {QStringLiteral("--child")});
      CHECK(child.waitForFinished(15000));
      CHECK(child.exitStatus()==QProcess::NormalExit && child.exitCode()==0);
    }
    std::cout << "PASS three process launches, each with 12 cold/restored/window-recreation scenarios\n";
    return 0;
  }
  dalinira::test::ScopedRecordingBackend backend;
  WindowSequence sequence; app.installEventFilter(&sequence);
  for(auto layout:{dalinira::layout::BrowserLayoutMode::Classic,dalinira::layout::BrowserLayoutMode::VerticalTabsLeft,
      dalinira::layout::BrowserLayoutMode::VerticalTabsRight,dalinira::layout::BrowserLayoutMode::FloatingSidebar}) {
    QSettings().clear(); dalinira::layout::setPersistedLayoutMode(layout);
    QTemporaryDir dir; CHECK(dir.isValid());
    BrowserProfileService profile(dir.path(),nullptr);
    SessionStore store(dir.path());
    QVector<SavedTab> saved;
    for(int i=0;i<3;i++) {SavedTab tab;tab.url=QUrl(QStringLiteral("https://restored.example/%1").arg(i));tab.active=i==1;saved.append(tab);}
    CHECK(store.saveSavedTabs(saved));
    for(int launch=0;launch<3;launch++) {
      sequence.shown.clear(); sequence.nativeShown.clear();
      TabManager tabs; BrowserServices services;services.profileService=&profile;services.tabManager=&tabs;
      {
        BrowserWindow window(services);
        settle(); CHECK(sequence.shown.isEmpty() && sequence.nativeShown.isEmpty()); CHECK(!window.isVisible());
        if(launch==0) window.ensureInitialTab(); else window.restoreSession(store.load());
        settle(); CHECK(sequence.shown.isEmpty() && sequence.nativeShown.isEmpty());
        window.show(); settle();
        CHECK(sequence.shown==QStringList{QStringLiteral("BrowserWindow:BrowserWindow")});
        CHECK(sequence.nativeShown==QList<QWindow *>{window.windowHandle()});
        CHECK(window.tabStrip()->count()==(launch==0?1:3));
        CHECK(window.close()); settle();
      }
      settle();
      CHECK(sequence.shown==QStringList{QStringLiteral("BrowserWindow:BrowserWindow")});
      for(auto *w:QApplication::topLevelWidgets()) CHECK(!w->isVisible());
    }
  }
  std::cout << "PASS cold, restored and repeated launches: only the intended BrowserWindow is shown (recording engine)\n";
}
