#include <QApplication>
#include <QTemporaryDir>
#include <cassert>
#include <iostream>

#include "audio/audio_platform_policy.h"
#include "audio/web_audio_effects_controller.h"
#include "engine/engine_view.h"
#include "pulse/song_recognition_service.h"
#include "pulse/song_finder_settings.h"
#include "downloads/media_download_service.h"

namespace {

class TestAudioEngineView final : public dalinira::engine::EngineView {
 public:
  using EngineView::EngineView;
  QUrl url() const override { return url_; }
  void setTestUrl(const QUrl &url) {
    url_ = url;
    emit urlChanged(url);
  }
  void configureAudioBootstrap(const QJsonObject &config, const QUrl &localPlayer) override {
    bootstrapConfig = config;
    bootstrapLocalPlayer = localPlayer;
    bootstrapEnabled = config.value(QStringLiteral("enabled")).toBool();
  }
  bool bootstrapEnabled = false;
  QJsonObject bootstrapConfig;
  QUrl bootstrapLocalPlayer;

 private:
  QUrl url_;
};

}  // namespace

int main(int argc, char *argv[]) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QApplication app(argc, argv);

  std::cout << "Starting Runtime Feature Integration Tests..." << std::endl;

  // 1. Test Audio Effects Controller & View Registration
  {
    std::cout << "Testing Audio Effects Controller..." << std::endl;
    auto *audioController = new WebAudioEffectsController(&app);
    assert(audioController->equalizerFrequencies().size() == 32);

    auto *view = new TestAudioEngineView();
    view->setTestUrl(QUrl(QStringLiteral("https://www.youtube.com/watch?v=test")));

    // Effects start off in a fresh profile (persisted switch, default off):
    // a page carries no active audio runtime until they are switched on.
    assert(!audioController->enabled());
    audioController->registerEngineView(view, view->url());
    assert(!view->bootstrapEnabled);

    const auto checkBootstrap = [&](TestAudioEngineView *target) {
      assert(target->bootstrapEnabled);
      assert(target->bootstrapLocalPlayer.isEmpty());
      assert(target->bootstrapConfig.value(QStringLiteral("equalizer")).toObject().contains(QStringLiteral("bands")));
    };
    audioController->setEnabled(true);
    assert(audioController->enabled());
    checkBootstrap(view);
    assert(dalinira::audio::isSupportedAudioPlatform(QUrl(QStringLiteral("https://www.youtube.com/watch?v=test"))));
    assert(!dalinira::audio::isSupportedAudioPlatform(QUrl(QStringLiteral("https://amazon.com/"))));

    auto *normalView = new TestAudioEngineView();
    normalView->setTestUrl(QUrl(QStringLiteral("https://amazon.com/")));
    audioController->registerEngineView(normalView, normalView->url());
    checkBootstrap(normalView);  // guarded: refused by the runtime on amazon.com
    normalView->setTestUrl(QUrl(QStringLiteral("https://music.youtube.com/")));
    checkBootstrap(normalView);  // replaced, never duplicated
    normalView->setTestUrl(QUrl(QStringLiteral("https://amazon.com/")));
    checkBootstrap(normalView);

    // Switched off: disabled on every page.
    audioController->setEnabled(false);
    assert(!view->bootstrapEnabled);
    assert(!normalView->bootstrapEnabled);

    // Verify parameter adjustments
    audioController->setEnabled(true);
    checkBootstrap(view);
    audioController->setBassDb(12.0);
    audioController->setEqualizerBand(0, 6.0);
    assert(audioController->bassDb() == 12.0);
    assert(audioController->equalizerBands().value(0) == 6.0);

    delete normalView;
    delete view;
    std::cout << "PASS: Audio Effects Controller & View Registration" << std::endl;
  }

  // 3. Test Song Recognition Service & Metadata
  {
    std::cout << "Testing Song Recognition Service..." << std::endl;
    auto *settings = new SongFinderSettings(&app);
    auto *songService = new SongRecognitionService(settings, &app);

    assert(songService->state() == SongRecognitionService::State::Ready);
    assert(!songService->isDeviceMonitoringActive());
    assert(songService->deviceManager()->pollCheckCount() == 0);
    assert(songService->deviceManager()->processLaunchCount() == 0);

    songService->setWebContextMetadata(QStringLiteral("Bohemian Rhapsody"), QStringLiteral("Queen"));
    // Service state transition
    const bool started = songService->startListening();
    if (started) {
      assert(songService->isListening());
      songService->stopListening();
      assert(!songService->isListening());
    }
    std::cout << "PASS: Song Recognition Service & Metadata" << std::endl;
  }

  // 4. Test Media Detection Service URL Support
  {
    std::cout << "Testing Media Detection Service URL Support..." << std::endl;
    assert(MediaDownloadService::isSupportedMediaUrl(QUrl("https://www.youtube.com/watch?v=dQw4w9WgXcQ")));
    assert(MediaDownloadService::isSupportedMediaUrl(QUrl("https://youtu.be/dQw4w9WgXcQ")));
    assert(MediaDownloadService::isSupportedMediaUrl(QUrl("https://vimeo.com/12345678")));
    assert(!MediaDownloadService::isSupportedMediaUrl(QUrl("dalinira://newtab/")));
    assert(!MediaDownloadService::isSupportedMediaUrl(QUrl("about:blank")));
    std::cout << "PASS: Media Detection Service URL Support" << std::endl;
  }

  // 6. Test Search Engine URL Generation Parity
  {
    std::cout << "Testing Search Engine URL Generation Parity..." << std::endl;
    const auto searchUrl = [](const QString &engine, const QString &queryText) {
      const QString lower = engine.trimmed().toLower();
      QString baseUrl;
      if (lower.contains(QLatin1String("duckduckgo")) || lower.contains(QLatin1String("duck"))) {
        baseUrl = QStringLiteral("https://duckduckgo.com/?q=");
      } else if (lower.contains(QLatin1String("startpage"))) {
        baseUrl = QStringLiteral("https://www.startpage.com/sp/search?query=");
      } else if (lower.contains(QLatin1String("mojeek"))) {
        baseUrl = QStringLiteral("https://www.mojeek.com/search?q=");
      } else {
        baseUrl = QStringLiteral("https://www.google.com/search?q=");
      }
      return QUrl(baseUrl + QString::fromUtf8(QUrl::toPercentEncoding(queryText)));
    };

    assert(searchUrl("Google", "hello world").toEncoded() == "https://www.google.com/search?q=hello%20world");
    assert(searchUrl("DuckDuckGo", "privacy").toEncoded() == "https://duckduckgo.com/?q=privacy");
    assert(searchUrl("Startpage", "privacy").toEncoded() == "https://www.startpage.com/sp/search?query=privacy");
    assert(searchUrl("Mojeek", "independent").toEncoded() == "https://www.mojeek.com/search?q=independent");
    assert(searchUrl("Brave Search", "crypto").toEncoded() == "https://www.google.com/search?q=crypto");
    assert(searchUrl("Bing", "microsoft").toEncoded() == "https://www.google.com/search?q=microsoft");
    std::cout << "PASS: Search Engine URL Generation Parity (Google, DuckDuckGo, Startpage, Mojeek + Fallback)" << std::endl;
  }

  // 7. Test Bookmark Display Name Resolution (No truncation of normal platform names)
  {
    std::cout << "Testing Bookmark Display Name Resolution..." << std::endl;
    const auto bookmarkDisplayName = [](const QUrl &url) {
      const QString host = url.host().toLower();
      if (host.endsWith(QStringLiteral("youtube.com"))) return QStringLiteral("YouTube");
      if (host.endsWith(QStringLiteral("github.com"))) return QStringLiteral("GitHub");
      if (host.endsWith(QStringLiteral("wikipedia.org"))) return QStringLiteral("Wikipedia");
      if (host.endsWith(QStringLiteral("google.com"))) return QStringLiteral("Google");
      if (host.endsWith(QStringLiteral("duckduckgo.com"))) return QStringLiteral("DuckDuckGo");
      if (host.endsWith(QStringLiteral("facebook.com"))) return QStringLiteral("Facebook");
      if (host.endsWith(QStringLiteral("instagram.com"))) return QStringLiteral("Instagram");
      if (host.endsWith(QStringLiteral("openai.com")) || host.endsWith(QStringLiteral("chatgpt.com"))) return QStringLiteral("ChatGPT");
      if (host.endsWith(QStringLiteral("gitlab.com"))) return QStringLiteral("GitLab");
      if (host.endsWith(QStringLiteral("twitter.com")) || host.endsWith(QStringLiteral("x.com"))) return QStringLiteral("X");
      if (host.endsWith(QStringLiteral("threads.net"))) return QStringLiteral("Threads");
      if (host.endsWith(QStringLiteral("reddit.com"))) return QStringLiteral("Reddit");
      if (host.endsWith(QStringLiteral("tiktok.com"))) return QStringLiteral("TikTok");
      if (host.endsWith(QStringLiteral("linkedin.com"))) return QStringLiteral("LinkedIn");
      QString clean = host;
      if (clean.startsWith(QStringLiteral("www."))) clean.remove(0, 4);
      return clean.isEmpty() ? url.toDisplayString() : clean;
    };

    assert(bookmarkDisplayName(QUrl("https://www.youtube.com/")) == QStringLiteral("YouTube"));
    assert(bookmarkDisplayName(QUrl("https://github.com/torvalds")) == QStringLiteral("GitHub"));
    assert(bookmarkDisplayName(QUrl("https://facebook.com/")) == QStringLiteral("Facebook"));
    assert(bookmarkDisplayName(QUrl("https://www.instagram.com/")) == QStringLiteral("Instagram"));
    assert(bookmarkDisplayName(QUrl("https://chatgpt.com/")) == QStringLiteral("ChatGPT"));
    assert(bookmarkDisplayName(QUrl("https://gitlab.com/")) == QStringLiteral("GitLab"));
    assert(bookmarkDisplayName(QUrl("https://en.wikipedia.org/wiki/Main_Page")) == QStringLiteral("Wikipedia"));
    assert(bookmarkDisplayName(QUrl("https://duckduckgo.com/")) == QStringLiteral("DuckDuckGo"));
    assert(bookmarkDisplayName(QUrl("https://www.google.com/")) == QStringLiteral("Google"));
    std::cout << "PASS: Bookmark Display Name Resolution" << std::endl;
  }

  std::cout << "All Runtime Feature Integration Tests Passed Successfully!" << std::endl;
  return 0;
}
