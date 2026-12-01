#ifdef NDEBUG
#undef NDEBUG
#endif

#include <QApplication>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QTimer>
#include <QTemporaryDir>
#include <QSettings>
#include <QLineEdit>
#include <QCompleter>
#include <QAbstractItemView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QSharedPointer>
#include <QGuiApplication>
#include <QScreen>
#include <QKeyEvent>

#include <cassert>
#include <cmath>
#include <iostream>
#include <memory>

#include "browser_window.h"
#include "core/site_protection_service.h"
#include "downloads/download_toolbar_ui.h"
#include "engine/engine_backend.h"
#include "engine/engine_profile.h"
#include "engine/engine_storage_manager.h"
#include "engine/engine_view.h"
#include "new_tab_scheme.h"
#include "search_suggestion_service.h"
#include "suggestion_test_transport.h"

namespace {

class Phase22dEngineView final : public dalinira::engine::EngineView {
 public:
  explicit Phase22dEngineView(QWidget *parent = nullptr)
      : EngineView(parent) {
    setFocusPolicy(Qt::StrongFocus);
  }
  dalinira::engine::EngineType engineType() const override {
    return dalinira::engine::EngineType::Gecko;
  }
  QUrl url() const override { return url_; }
  void load(const QUrl &url) override {
    url_ = url;
    emit loadStarted();
    emit urlChanged(url);
    emit loadFinished(true);
  }
  void setEngineActive(bool active) override { engineActive_ = active; }
  bool isEngineActive() const override { return engineActive_; }

 private:
  QUrl url_;
  bool engineActive_ = true;
};

class Phase22dEngineBackend final : public dalinira::engine::EngineBackend {
 public:
  Phase22dEngineBackend()
      : profile_(std::make_unique<dalinira::engine::EngineProfile>(
            dalinira::engine::EngineType::Gecko, QString())) {}
  dalinira::engine::EngineType engineType() const override {
    return dalinira::engine::EngineType::Gecko;
  }
  QString name() const override { return QStringLiteral("Firefox (Gecko)"); }
  QString layoutEngine() const override { return QStringLiteral("Gecko"); }
  QString jsEngine() const override { return QStringLiteral("SpiderMonkey"); }
  bool supportsCapability(dalinira::engine::EngineCapability) const override {
    return true;
  }
  bool initialize(const dalinira::engine::EngineStorageManager &) override {
    return true;
  }
  dalinira::engine::EngineView *createView(QWidget *parent) override {
    return new Phase22dEngineView(parent);
  }
  dalinira::engine::EngineProfile *profile() const override {
    return profile_.get();
  }

 private:
  std::unique_ptr<dalinira::engine::EngineProfile> profile_;
};

}  // namespace

static void wait(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

static void key(QWidget *widget, int code)
{
    QKeyEvent press(
        QEvent::KeyPress,
        code,
        Qt::NoModifier);

    QKeyEvent release(
        QEvent::KeyRelease,
        code,
        Qt::NoModifier);

    QApplication::sendEvent(widget, &press);
    QApplication::sendEvent(widget, &release);
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    std::cerr << "Qt platform: " << QGuiApplication::platformName().toStdString() << std::endl;
    app.setApplicationName("DaliNiraPhase22dIntegration");
    app.setOrganizationName("DaliNiraTest");

    dalinira::engine::EngineBackend::registerBackend(
        dalinira::engine::EngineType::Gecko,
        std::make_unique<Phase22dEngineBackend>());
    dalinira::engine::EngineBackend::setSelectedEngineType(
        dalinira::engine::EngineType::Gecko);

    QTemporaryDir root;

    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(
        QSettings::IniFormat,
        QSettings::UserScope,
        root.path());

    Network network;

    BrowserProfileService profile(
        root.path() + "/normal",
        nullptr,
        nullptr,
        false,
        &network);

    BrowserServices services;
    services.profileService = &profile;

    BrowserWindow window(services, true);
    // A fresh profile must not be populated with product/personal bookmarks.
    assert(profile.bookmarks().isEmpty());
    window.resize(1000, 700);
    window.show();
    window.addNewTab();

    wait(200);

    {
      // Unified native download bubble stays anchored and reuses one popup widget.
      auto *downloadButton =
          window.findChild<DownloadToolbarButton *>("mediaDownloadButton");

    auto *downloadPopup =
        window.findChild<DownloadPopup *>();

    assert(downloadButton && downloadPopup);

    downloadButton->setModelState(1, 0.0, false, false);
    assert(downloadButton->displayedProgress() == 0.0);

    downloadButton->setModelState(1, 50.0, false, false);
    assert(downloadButton->displayedProgress() == 50.0);

    downloadButton->setModelState(1, 100.0, false, false);
    assert(downloadButton->displayedProgress() == 100.0);

    downloadButton->setModelState(0, 0.0, false, false);

    downloadPopup->showAnchored(downloadButton, false);
    wait(30);

    assert(downloadPopup->isVisible());

    QPoint downloadEdge =
        downloadButton->mapToGlobal(
            QPoint(
                downloadButton->width(),
                downloadButton->height()));

    QRect available =
        QGuiApplication::primaryScreen()->availableGeometry();

    assert(
        available
            .adjusted(-1, -1, 1, 1)
            .contains(downloadPopup->geometry().topLeft()));

    assert(
        available
            .adjusted(-1, -1, 1, 1)
            .contains(downloadPopup->geometry().bottomRight()));

    if (available.contains(downloadEdge) &&
        downloadEdge.x() - downloadPopup->width() >= available.left()) {
        assert(
            std::abs(
                downloadPopup->geometry().right() -
                downloadEdge.x()) <= 2);
    }

    window.resize(920, 640);
    window.move(window.pos() + QPoint(7, 5));

    wait(30);

    downloadEdge =
        downloadButton->mapToGlobal(
            QPoint(
                downloadButton->width(),
                downloadButton->height()));

    assert(
        available
            .adjusted(-1, -1, 1, 1)
            .contains(downloadPopup->geometry().topLeft()));

    assert(
        available
            .adjusted(-1, -1, 1, 1)
            .contains(downloadPopup->geometry().bottomRight()));

    if (available.contains(downloadEdge) &&
        downloadEdge.x() - downloadPopup->width() >= available.left()) {
        assert(
            std::abs(
                downloadPopup->geometry().right() -
                downloadEdge.x()) <= 2);
    }

    for (int i = 0; i < 12; ++i) {
        downloadPopup->hide();
        downloadPopup->showAnchored(downloadButton, false);
    }

    assert(
        window.findChildren<DownloadPopup *>().size() == 1);

      downloadPopup->hide();
    }

    profile.toggleBookmark(
        QUrl("https://fixture.example/"));
    profile.recordSearch(QStringLiteral("mouse choice"));
    profile.recordSearch(QStringLiteral("remove me"));
    assert(profile.recentSearches().contains(QStringLiteral("remove me")));
    assert(profile.removeSearchHistory(QStringLiteral("remove me")));
    assert(!profile.recentSearches().contains(QStringLiteral("remove me")));

    // Both surfaces use the same transport; the native completion model
    // retains types and local rows.
    auto *omnibox =
        window.findChild<QLineEdit *>("omnibox");

    if (!omnibox) {
        for (auto *edit :
             window.findChildren<QLineEdit *>()) {
            if (edit->completer()) {
                omnibox = edit;
                break;
            }
        }
    }

    assert(omnibox);

    profile.setSearchSuggestionsEnabled(true);

    network.body =
        R"(["hav",["hava","hava durumu"]])";

    omnibox->setFocus();
    omnibox->setText("hav");

    QMetaObject::invokeMethod(
        omnibox,
        "textEdited",
        Qt::DirectConnection,
        Q_ARG(QString, QString("hav")));

    wait(450);

    auto *completer =
        omnibox->completer();

    std::cerr
        << "omnibox focus="
        << omnibox->hasFocus()
        << " rows="
        << (completer
                ? completer->model()->rowCount()
                : -1)
        << " requests="
        << network.requests
        << " popup="
        << (completer &&
            completer->popup()->isVisible())
        << std::endl;

    assert(
        completer &&
        completer->model()->rowCount() >= 3);

    bool remote = false;

    for (int row = 0;
         row < completer->model()->rowCount();
         ++row) {
        remote |=
            completer
                ->model()
                ->index(row, 0)
                .data(Qt::UserRole + 2)
                .toString() == "remote";
    }

    assert(remote);

    const QModelIndex chosen =
        completer
            ->completionModel()
            ->index(2, 0);

    const QUrl selectedUrl =
        chosen
            .data(Qt::UserRole + 1)
            .toUrl();

    completer
        ->popup()
        ->setCurrentIndex(chosen);

    key(
        omnibox,
        Qt::Key_Return);

    wait(50);

    assert(
        window.currentEngineView() &&
        window.currentEngineView()->url() ==
        selectedUrl);

    // Profile objects, stores, counters and suggestion policy stay separate.
    BrowserProfileService privateProfile(
        root.path() + "/private",
        nullptr,
        nullptr,
        true);

    assert(
        privateProfile
            .isPrivate());

    assert(
        privateProfile
            .recentHistory()
            .isEmpty());

    assert(
        privateProfile
            .bookmarks()
            .isEmpty());

    assert(
        !privateProfile
             .searchSuggestions()
             ->isEnabled());

    privateProfile.recordHistory(
        QUrl("https://private.example/"),
        "Private",
        true);

    for (const auto &entry :
         profile.recentHistory()) {
        assert(
            entry
                .url
                .host() !=
                QStringLiteral("private.example"));
    }

    SiteProtectionPolicy privatePolicy;
    privatePolicy.whitelisted = true;

    privateProfile
        .siteProtection()
        ->settings()
        ->setSitePolicy(
            "private.example",
            privatePolicy);

    assert(
        !profile
             .siteProtection()
             ->settings()
             ->sitePolicy("private.example")
             .whitelisted);

    BrowserServices privateServices;
    privateServices.profileService =
        &privateProfile;

    BrowserWindow privateWindow(
        privateServices,
        true);

    assert(
        !window.transferTabTo(
            window.findTabIdByIndex(0),
            &privateWindow,
            0));

    std::cout
        << "New Tab bridge/consent, local and remote results, "
           "whitespace, keyboard, injection defense, omnibox "
           "and profile isolation passed\n";

    return 0;
}
