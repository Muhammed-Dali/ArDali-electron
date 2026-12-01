#include <QApplication>
#include <QHBoxLayout>
#include <QSettings>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <iostream>
#include <utility>
#include "layout/browser_layout_controller.h"
#include "layout/browser_side_panel_controller.h"

#define CHECK(c) do { if (!(c)) { std::cerr << "Failed at " << __LINE__ << ": " << #c << '\n'; return 1; } } while (false)

class ScriptView : public dalinira::engine::EngineView {
 public:
  void runJavaScript(const QString &, std::function<void(const QVariant &)> callback = {}) override {
    replies.append(std::move(callback));
  }
  void reply(const QString &css) {
    auto callbacks = std::exchange(replies, {});
    for (const auto &callback : callbacks) if (callback) callback(css);
  }
  QList<std::function<void(const QVariant &)>> replies;
};

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  QTemporaryDir settings;
  CHECK(settings.isValid());
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
  app.setOrganizationName(QStringLiteral("PanelControllerTest"));
  app.setApplicationName(QStringLiteral("PanelControllerTest"));
  using namespace dalinira::layout;
  QWidget window;
  QWidget body(&window);
  QHBoxLayout bodyLayout(&body);
  BrowserSidePanel panel(&body);
  QStackedWidget pages(&body);
  bodyLayout.addWidget(&pages);
  ScriptView first, second;
  pages.addWidget(&first);
  pages.addWidget(&second);
  BrowserLayoutController layout(&window, &body, &bodyLayout, &panel, &pages);
  BrowserSidePanelController controller(&panel, &layout, [] { return QStringLiteral("/tmp/managed-panel-fixture.png"); });
  const auto settle = [] { for (int i = 0; i < 8; ++i) QApplication::processEvents(); };
  const QString css = QStringLiteral(R"css({"image":"url(managed-background)","color":"rgb(10, 20, 30)","overlay":"rgba(0, 0, 0, 0.4)"})css");

  controller.applyLayoutMode(BrowserLayoutMode::FloatingSidebar, false);
  controller.setTabs({{{1, QStringLiteral("First"), {}, false, false}, &first},
                      {{2, QStringLiteral("Second"), {}, false, true}, &second}}, 0);
  CHECK(panel.tabCount() == 2 && panel.tabTitle(1) == QLatin1String("Second"));
  controller.setActivePage({1, &first, true, false});
  controller.refreshBackdrop();
  controller.refreshBackdrop();
  settle();
  CHECK(first.replies.size() == 1 && layout.sidePanelState() == SidePanelState::Docked);

  // A late reply from the previous tab must not tint the newly selected site.
  controller.setActivePage({2, &second, false, false});
  first.reply(css);
  settle();
  CHECK(!panel.newTabBackdrop().valid);

  controller.setActivePage({2, &second, true, false});
  settle();
  second.reply(css);
  CHECK(panel.newTabBackdrop().valid && panel.newTabBackdrop().baseColor == QColor(10, 20, 30));
  CHECK(panel.newTabBackdrop().imagePath == QLatin1String("/tmp/managed-panel-fixture.png"));
  CHECK(qAbs(panel.newTabBackdrop().overlay.alphaF() - .4) < .01);

  // Even the same tab can have moved on to another document/loading state.
  controller.refreshBackdrop();
  settle();
  controller.setActivePage({2, &second, true, true});
  second.reply(css);
  settle();
  CHECK(!panel.newTabBackdrop().valid);

  controller.setActivePage({1, &first, true, false});
  settle();
  controller.applyLayoutMode(BrowserLayoutMode::Classic, false);
  first.reply(css);
  CHECK(!panel.newTabBackdrop().valid);
  CHECK(layout.currentMode() == BrowserLayoutMode::Classic);

  // A page's delayed callback may outlive its panel coordinator.
  {
    BrowserSidePanelController temporary(&panel, &layout);
    temporary.applyLayoutMode(BrowserLayoutMode::VerticalTabsRight, false);
    temporary.setActivePage({1, &first, true, false});
    settle();
    CHECK(first.replies.size() == 1);
    CHECK(BrowserSidePanelController::preferredDockedMode() == BrowserLayoutMode::VerticalTabsRight);
  }
  first.reply(css);
  CHECK(!panel.newTabBackdrop().valid);
  std::cout << "PASS panel snapshots, coalesced backdrop requests, stale replies and coordinator lifetime\n";
}
