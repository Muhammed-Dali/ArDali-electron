#include "web_audio_effects_controller.h"
#include "core/application_identity.h"

#include "audio_platform_policy.h"
#include "audio_effects_runtime.h"
#include "engine/engine_view.h"

#include <QFile>
#include <QDir>
#include <QCoreApplication>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QRegularExpression>
#include <QSharedPointer>
#include <QStringDecoder>
#include <QStringList>
#include <QStandardPaths>

#include <algorithm>
#include <array>
#include <cmath>
#include "i18n/i18n.h"

namespace {
// Set only by native tab construction, before loading a one-file player.
QUrl authorizedLocalPlayer(const QObject *view, const QUrl &url) {
  static const QRegularExpression player(QStringLiteral("^http://127\\.0\\.0\\.1:[0-9]+/[a-f0-9]{32}/player$"));
  return view && view->property("dalinira-trusted-local-media").toBool() &&
      view->property("dalinira-local-media-url").toUrl() == url &&
      player.match(url.toString(QUrl::FullyEncoded)).hasMatch()
      ? url : QUrl{};
}

// Any tab page (EngineView); the local player marks itself.
bool isAudioEligibleView(const QObject *view, const QUrl &url) {
  if (dalinira::audio::isSupportedAudioPlatform(url)) return true;
  return !authorizedLocalPlayer(view, url).isEmpty();
}

constexpr double kMinPreampDb = -24.0;
constexpr double kMaxPreampDb = 24.0;
constexpr double kMinEqDb = -12.0;
constexpr double kMaxEqDb = 12.0;
constexpr double kMinBalance = -100.0;
constexpr double kMaxBalance = 100.0;
constexpr double kMinStereoExpanderPercent = 0.0;
constexpr double kMaxStereoExpanderPercent = 200.0;
constexpr double kMinReverbRoomSizeMs = 0.0;
constexpr double kMaxReverbRoomSizeMs = 3000.0;
constexpr double kMinReverbDamping = 0.0;
constexpr double kMaxReverbDamping = 1.0;
constexpr double kMinReverbWetDryDb = -96.0;
constexpr double kMaxReverbWetDryDb = 0.0;
constexpr double kMinReverbHfRatio = 0.001;
constexpr double kMaxReverbHfRatio = 0.999;
constexpr double kMinReverbInputGainDb = -96.0;
constexpr double kMaxReverbInputGainDb = 12.0;
constexpr double kMinCompressorThresholdDb = -60.0;
constexpr double kMaxCompressorThresholdDb = 0.0;
constexpr double kMinCompressorRatio = 1.0;
constexpr double kMaxCompressorRatio = 20.0;
constexpr double kMinCompressorAttackMs = 0.1;
constexpr double kMaxCompressorAttackMs = 100.0;
constexpr double kMinCompressorReleaseMs = 10.0;
constexpr double kMaxCompressorReleaseMs = 1000.0;
constexpr double kMinCompressorMakeupDb = -12.0;
constexpr double kMaxCompressorMakeupDb = 24.0;
constexpr double kMinCompressorKneeDb = 0.0;
constexpr double kMaxCompressorKneeDb = 10.0;
constexpr double kMinLimiterCeilingDb = -12.0;
constexpr double kMaxLimiterCeilingDb = 0.0;
constexpr double kMinLimiterReleaseMs = 10.0;
constexpr double kMaxLimiterReleaseMs = 500.0;
constexpr double kMinLimiterLookaheadMs = 0.0;
constexpr double kMaxLimiterLookaheadMs = 20.0;
constexpr double kMinLimiterGainDb = -12.0;
constexpr double kMaxLimiterGainDb = 12.0;
constexpr double kMinBassEnhancerFrequencyHz = 20.0;
constexpr double kMaxBassEnhancerFrequencyHz = 120.0;
constexpr double kMinBassEnhancerGainDb = 0.0;
constexpr double kMaxBassEnhancerGainDb = 18.0;
constexpr double kMinBassEnhancerHarmonicsPercent = 0.0;
constexpr double kMaxBassEnhancerHarmonicsPercent = 100.0;
constexpr double kMinBassEnhancerWidth = 0.5;
constexpr double kMaxBassEnhancerWidth = 3.0;
constexpr double kMinBassEnhancerMixPercent = 0.0;
constexpr double kMaxBassEnhancerMixPercent = 100.0;
constexpr double kMinAutoGainTargetDbfs = -24.0;
constexpr double kMaxAutoGainTargetDbfs = 0.0;
constexpr double kMinAutoGainMaxGainDb = 0.0;
constexpr double kMaxAutoGainMaxGainDb = 24.0;
// Updating an AudioParam is cheap; repeatedly rescheduling the entire 32-band
// graph while a dial is dragged is not.  This matches the old engine's live
// control cadence while still feeling immediate in the UI.
constexpr int kApplyCoalesceMs = 72;

constexpr auto kReverbModuleId = "reverb";
constexpr auto kCompressorModuleId = "compressor";
constexpr auto kLimiterModuleId = "limiter";
constexpr auto kBassEnhancerModuleId = "bassboost";
constexpr auto kAutoGainModuleId = "autogain";

double finiteClamped(double value, double minimum, double maximum, double fallback) {
  return std::clamp(std::isfinite(value) ? value : fallback, minimum, maximum);
}

struct ReverbPresetDefinition {
  const char *id;
  double roomSizeMs;
  double damping;
  double wetDryDb;
  double hfRatio;
  double inputGainDb;
};

constexpr std::array<ReverbPresetDefinition, 10> kReverbPresets = {{
    {"smallRoom", 500.0, 0.80, -15.0, 0.50, 0.0},
    {"largeRoom", 1500.0, 0.50, -10.0, 0.70, 0.0},
    {"concertHall", 2500.0, 0.30, -8.0, 0.80, 0.0},
    {"cathedral", 3000.0, 0.20, -6.0, 0.90, 0.0},
    {"studioPlate", 900.0, 0.62, -12.0, 0.75, 0.0},
    {"arena", 2800.0, 0.28, -7.0, 0.84, 1.0},
    {"vocalRoom", 720.0, 0.68, -13.0, 0.72, 0.5},
    {"ambientWash", 2200.0, 0.38, -9.0, 0.86, -0.5},
    {"slapback", 280.0, 0.78, -18.0, 0.55, 0.0},
    {"dreamVox", 1400.0, 0.46, -11.0, 0.88, 0.8},
}};

struct CompressorPresetDefinition {
  const char *id;
  double thresholdDb;
  double ratio;
  double attackMs;
  double releaseMs;
  double makeupDb;
  double kneeDb;
};

constexpr std::array<CompressorPresetDefinition, 5> kCompressorPresets = {{
    {"gentle", -18.0, 2.2, 18.0, 180.0, 1.5, 5.0},
    {"vocal", -24.0, 3.2, 8.0, 120.0, 3.0, 4.0},
    {"night", -30.0, 4.8, 12.0, 260.0, 2.0, 6.0},
    {"punch", -16.0, 5.5, 4.0, 90.0, 2.5, 2.0},
    {"broadcast", -22.0, 6.0, 3.0, 160.0, 4.0, 3.0},
}};

struct LimiterPresetDefinition {
  const char *id;
  double ceilingDb;
  double releaseMs;
  double lookaheadMs;
  double gainDb;
};

struct AutoGainPresetDefinition {
  const char *id;
  double targetDbfs;
  double maxGainDb;
  const char *speed;
};

constexpr std::array<LimiterPresetDefinition, 5> kLimiterPresets = {{
    {"transparent", -1.0, 180.0, 5.0, 0.0},
    {"loud", -0.5, 90.0, 7.0, 4.0},
    {"streaming", -1.0, 130.0, 6.0, 2.0},
    {"night", -2.0, 240.0, 8.0, -1.0},
    {"safe", -3.0, 180.0, 10.0, 0.0},
}};

constexpr std::array<AutoGainPresetDefinition, 4> kAutoGainPresets = {{
    {"balanced", -15.0, 10.0, "medium"},
    {"night", -20.0, 16.0, "slow"},
    {"loud", -12.0, 8.0, "fast"},
    {"speech", -14.0, 14.0, "medium"},
}};

const QStringList &moduleEnableIds() {
  static const QStringList ids{
      QStringLiteral("reverb"), QStringLiteral("compressor"), QStringLiteral("limiter"),
      QStringLiteral("bassboost"), QStringLiteral("autogain"),
  };
  return ids;
}

const ReverbPresetDefinition *reverbPresetDefinition(const QString &presetId) {
  const QString normalized = presetId.trimmed();
  const auto found = std::find_if(kReverbPresets.cbegin(), kReverbPresets.cend(), [&normalized](const ReverbPresetDefinition &preset) {
    return normalized == QLatin1String(preset.id);
  });
  return found == kReverbPresets.cend() ? nullptr : &*found;
}

const CompressorPresetDefinition *compressorPresetDefinition(const QString &presetId) {
  const QString normalized = presetId.trimmed().toLower();
  const auto found = std::find_if(kCompressorPresets.cbegin(), kCompressorPresets.cend(),
                                  [&normalized](const CompressorPresetDefinition &preset) {
    return normalized == QLatin1String(preset.id);
  });
  return found == kCompressorPresets.cend() ? nullptr : &*found;
}

const LimiterPresetDefinition *limiterPresetDefinition(const QString &presetId) {
  const QString normalized = presetId.trimmed().toLower();
  const auto found = std::find_if(kLimiterPresets.cbegin(), kLimiterPresets.cend(),
                                  [&normalized](const LimiterPresetDefinition &preset) {
    return normalized == QLatin1String(preset.id);
  });
  return found == kLimiterPresets.cend() ? nullptr : &*found;
}

const AutoGainPresetDefinition *autoGainPresetDefinition(const QString &presetId) {
  const QString normalized = presetId.trimmed().toLower();
  const auto found = std::find_if(kAutoGainPresets.cbegin(), kAutoGainPresets.cend(),
                                  [&normalized](const AutoGainPresetDefinition &preset) {
    return normalized == QLatin1String(preset.id);
  });
  return found == kAutoGainPresets.cend() ? nullptr : &*found;
}

QString jsonLiteral(const QString &value) {
  return QString::fromUtf8(QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
}

QString jsonNumberArray(const QVector<double> &values) {
  QJsonArray array;
  for (const double value : values) array.append(value);
  return QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact));
}

struct CompressorMeterAggregation {
  int remaining = 0;
  double reductionDb = 0.0;
  bool available = false;
};

QString resolveDaliModulePath(const QString &relativeSubPath) {
  const QDir appDir(dalinira::application_identity::applicationDirectory());
  const QStringList candidates{
      appDir.absoluteFilePath(relativeSubPath),
      appDir.absoluteFilePath(QStringLiteral("../lib/dalinira-browser/") + relativeSubPath),
      appDir.absoluteFilePath(QStringLiteral("../lib64/dalinira-browser/") + relativeSubPath),
      QStringLiteral("/usr/lib/dalinira-browser/") + relativeSubPath,
      QStringLiteral("/usr/local/lib/dalinira-browser/") + relativeSubPath,
      appDir.absoluteFilePath(QStringLiteral("../share/dalinira-browser/") + relativeSubPath),
      QStringLiteral("/usr/share/dalinira-browser/") + relativeSubPath,
  };
  for (const QString &candidate : candidates) {
    if (QFile::exists(candidate)) {
      return candidate;
    }
  }
  return appDir.absoluteFilePath(relativeSubPath);
}
}  // namespace

WebAudioEffectsController::WebAudioEffectsController(QObject *parent, bool persistenceEnabled)
    : QObject(parent), persistenceEnabled_(persistenceEnabled) {
  qRegisterMetaType<WebAudioEffectsController::Status>();
  modules_[OutputModule].relativePath = DALINIRA_WEB_OUTPUT_DALI_MODULE_RELATIVE_PATH;
  modules_[EqModule].relativePath = DALINIRA_WEB_EQ32_DALI_MODULE_RELATIVE_PATH;
  modules_[CompressorModule].relativePath = DALINIRA_WEB_COMPRESSOR_DALI_MODULE_RELATIVE_PATH;
  modules_[LimiterModule].relativePath = DALINIRA_WEB_LIMITER_DALI_MODULE_RELATIVE_PATH;
  modules_[BassEnhancerModule].relativePath = DALINIRA_WEB_BASS_ENHANCER_DALI_MODULE_RELATIVE_PATH;
  modules_[AutoGainModule].relativePath = DALINIRA_WEB_AUTO_GAIN_DALI_MODULE_RELATIVE_PATH;
  persistTimer_.setSingleShot(true);
  persistTimer_.setInterval(180);
  connect(&persistTimer_, &QTimer::timeout, this, &WebAudioEffectsController::persist);
  applyTimer_.setSingleShot(true);
  applyTimer_.setInterval(kApplyCoalesceMs);
  connect(&applyTimer_, &QTimer::timeout, this, &WebAudioEffectsController::applyToAllWebViews);
  QSettings settings;
  // Audio processing is opt-in.  Once the user enables it the value is
  // persisted immediately by setEnabled(), including for installed builds.
  enabled_ = settings.value(QStringLiteral("audioEffects/web/global/enabled"), false).toBool();
  preampDb_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/output/preampDb"), 0.0).toDouble(),
                            kMinPreampDb, kMaxPreampDb, 0.0);
  if (qEnvironmentVariableIntValue("DALINIRA_FEATURE_DIAGNOSTICS") == 1) {
    qInfo().noquote() << "[AUDIO] DALI runtime initialized";
    qInfo().noquote() << "[AUDIO] DSP module loaded:" << DALINIRA_WEB_OUTPUT_DALI_MODULE_RELATIVE_PATH;
  }
  equalizerBands_.resize(equalizerFrequencies().size());
  for (int index = 0; index < equalizerBands_.size(); ++index) {
    equalizerBands_[index] = finiteClamped(
        settings.value(QStringLiteral("audioEffects/web/equalizer/band%1").arg(index), 0.0).toDouble(),
        kMinEqDb, kMaxEqDb, 0.0);
  }
  bassDb_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/equalizer/bassDb"), 0.0).toDouble(),
                           kMinEqDb, kMaxEqDb, 0.0);
  midDb_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/equalizer/midDb"), 0.0).toDouble(),
                          kMinEqDb, kMaxEqDb, 0.0);
  trebleDb_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/equalizer/trebleDb"), 0.0).toDouble(),
                             kMinEqDb, kMaxEqDb, 0.0);
  stereoExpanderPercent_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/equalizer/stereoExpanderPercent"), 100.0).toDouble(),
      kMinStereoExpanderPercent, kMaxStereoExpanderPercent, 100.0);
  balance_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/equalizer/balance"), 0.0).toDouble(),
                            kMinBalance, kMaxBalance, 0.0);
  acousticSpace_ = settings.value(QStringLiteral("audioEffects/web/equalizer/acousticSpace"), QStringLiteral("off")).toString();
  if (acousticSpace_ != QStringLiteral("small") && acousticSpace_ != QStringLiteral("medium")
      && acousticSpace_ != QStringLiteral("large") && acousticSpace_ != QStringLiteral("hall")) {
    acousticSpace_ = QStringLiteral("off");
  }
  for (const QString &moduleId : moduleEnableIds()) {
    moduleEnabledStates_.insert(moduleId,
                                settings.value(QStringLiteral("audioEffects/web/%1/enabled").arg(moduleId), false).toBool());
  }
  reverbRoomSizeMs_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/reverb/roomSizeMs"), 1000.0).toDouble(),
                                     kMinReverbRoomSizeMs, kMaxReverbRoomSizeMs, 1000.0);
  reverbDamping_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/reverb/damping"), 0.5).toDouble(),
                                  kMinReverbDamping, kMaxReverbDamping, 0.5);
  reverbWetDryDb_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/reverb/wetDryDb"), -10.0).toDouble(),
                                   kMinReverbWetDryDb, kMaxReverbWetDryDb, -10.0);
  reverbHfRatio_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/reverb/hfRatio"), 0.7).toDouble(),
                                  kMinReverbHfRatio, kMaxReverbHfRatio, 0.7);
  reverbInputGainDb_ = finiteClamped(settings.value(QStringLiteral("audioEffects/web/reverb/inputGainDb"), 0.0).toDouble(),
                                      kMinReverbInputGainDb, kMaxReverbInputGainDb, 0.0);
  reverbPreset_ = settings.value(QStringLiteral("audioEffects/web/reverb/preset")).toString().trimmed();
  if (!reverbPresetDefinition(reverbPreset_)) reverbPreset_.clear();
  compressorThresholdDb_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/compressor/thresholdDb"), -20.0).toDouble(),
      kMinCompressorThresholdDb, kMaxCompressorThresholdDb, -20.0);
  compressorRatio_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/compressor/ratio"), 4.0).toDouble(),
      kMinCompressorRatio, kMaxCompressorRatio, 4.0);
  compressorAttackMs_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/compressor/attackMs"), 10.0).toDouble(),
      kMinCompressorAttackMs, kMaxCompressorAttackMs, 10.0);
  compressorReleaseMs_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/compressor/releaseMs"), 100.0).toDouble(),
      kMinCompressorReleaseMs, kMaxCompressorReleaseMs, 100.0);
  compressorMakeupDb_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/compressor/makeupDb"), 0.0).toDouble(),
      kMinCompressorMakeupDb, kMaxCompressorMakeupDb, 0.0);
  compressorKneeDb_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/compressor/kneeDb"), 3.0).toDouble(),
      kMinCompressorKneeDb, kMaxCompressorKneeDb, 3.0);
  compressorPreset_ = settings.value(QStringLiteral("audioEffects/web/compressor/preset")).toString().trimmed().toLower();
  if (!compressorPresetDefinition(compressorPreset_)) compressorPreset_.clear();
  limiterCeilingDb_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/limiter/ceilingDb"), -0.3).toDouble(),
      kMinLimiterCeilingDb, kMaxLimiterCeilingDb, -0.3);
  limiterReleaseMs_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/limiter/releaseMs"), 50.0).toDouble(),
      kMinLimiterReleaseMs, kMaxLimiterReleaseMs, 50.0);
  limiterLookaheadMs_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/limiter/lookaheadMs"), 5.0).toDouble(),
      kMinLimiterLookaheadMs, kMaxLimiterLookaheadMs, 5.0);
  limiterGainDb_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/limiter/gainDb"), 0.0).toDouble(),
      kMinLimiterGainDb, kMaxLimiterGainDb, 0.0);
  limiterPreset_ = settings.value(QStringLiteral("audioEffects/web/limiter/preset")).toString().trimmed().toLower();
  if (!limiterPresetDefinition(limiterPreset_)) limiterPreset_.clear();
  bassEnhancerFrequencyHz_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/bassEnhancer/frequencyHz"), 80.0).toDouble(),
      kMinBassEnhancerFrequencyHz, kMaxBassEnhancerFrequencyHz, 80.0);
  bassEnhancerGainDb_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/bassEnhancer/gainDb"), 6.0).toDouble(),
      kMinBassEnhancerGainDb, kMaxBassEnhancerGainDb, 6.0);
  bassEnhancerHarmonicsPercent_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/bassEnhancer/harmonics"), 50.0).toDouble(),
      kMinBassEnhancerHarmonicsPercent, kMaxBassEnhancerHarmonicsPercent, 50.0);
  bassEnhancerWidth_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/bassEnhancer/width"), 1.5).toDouble(),
      kMinBassEnhancerWidth, kMaxBassEnhancerWidth, 1.5);
  bassEnhancerMixPercent_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/bassEnhancer/mix"), 50.0).toDouble(),
      kMinBassEnhancerMixPercent, kMaxBassEnhancerMixPercent, 50.0);
  bassEnhancerDeep_ = settings.value(QStringLiteral("audioEffects/web/bassEnhancer/deep"), false).toBool();
  autoGainTargetDbfs_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/autoGain/targetDbfs"), -14.0).toDouble(),
      kMinAutoGainTargetDbfs, kMaxAutoGainTargetDbfs, -14.0);
  autoGainMaxGainDb_ = finiteClamped(
      settings.value(QStringLiteral("audioEffects/web/autoGain/maxGainDb"), 12.0).toDouble(),
      kMinAutoGainMaxGainDb, kMaxAutoGainMaxGainDb, 12.0);
  autoGainSpeed_ = settings.value(QStringLiteral("audioEffects/web/autoGain/speed"),
                                  QStringLiteral("medium")).toString().trimmed().toLower();
  if (autoGainSpeed_ != QStringLiteral("slow") && autoGainSpeed_ != QStringLiteral("fast")) {
    autoGainSpeed_ = QStringLiteral("medium");
  }
  autoGainPreset_ = settings.value(QStringLiteral("audioEffects/web/autoGain/preset"),
                                   QStringLiteral("balanced")).toString().trimmed().toLower();
  if (!autoGainPresetDefinition(autoGainPreset_)) autoGainPreset_ = QStringLiteral("balanced");
  status_.enabled = enabled_;
  status_.detail = I18n::text(QStringLiteral("audio.status_waiting_media"));
  status_.detailKey = QStringLiteral("audio.status_waiting_media");
}

WebAudioEffectsController::~WebAudioEffectsController() {
  if (persistenceEnabled_ && persistTimer_.isActive()) {
    persistTimer_.stop();
    persist();
  }
}

const QVector<int> &WebAudioEffectsController::equalizerFrequencies() {
  static const QVector<int> frequencies{20, 25, 31, 40, 50, 63, 80, 100,
                                        125, 160, 200, 250, 315, 400, 500, 630,
                                        800, 1000, 1300, 1600, 2000, 2500, 3200, 4000,
                                        5000, 6300, 8000, 10000, 12500, 16000, 20000, 22000};
  return frequencies;
}

double WebAudioEffectsController::equalizerBand(int index) const {
  return index >= 0 && index < equalizerBands_.size() ? equalizerBands_[index] : 0.0;
}

bool WebAudioEffectsController::isEqualizerActive() const {
  for (const double band : equalizerBands_) {
    if (std::abs(band) > 0.01) return true;
  }
  return false;
}

bool WebAudioEffectsController::isToneActive() const {
  return std::abs(bassDb_) > 0.01 || std::abs(midDb_) > 0.01 || std::abs(trebleDb_) > 0.01;
}

bool WebAudioEffectsController::isSpatialActive() const {
  return std::abs(stereoExpanderPercent_ - 100.0) > 0.5 || std::abs(balance_) > 0.5;
}

bool WebAudioEffectsController::moduleEnabled(const QString &moduleId) const {
  return moduleEnabledStates_.value(moduleId.trimmed().toLower(), false);
}

bool WebAudioEffectsController::reverbEnabled() const {
  return moduleEnabled(QLatin1String(kReverbModuleId));
}

bool WebAudioEffectsController::compressorEnabled() const {
  return moduleEnabled(QLatin1String(kCompressorModuleId));
}

bool WebAudioEffectsController::limiterEnabled() const {
  return moduleEnabled(QLatin1String(kLimiterModuleId));
}

bool WebAudioEffectsController::bassEnhancerEnabled() const {
  return moduleEnabled(QLatin1String(kBassEnhancerModuleId));
}

bool WebAudioEffectsController::autoGainEnabled() const {
  return moduleEnabled(QLatin1String(kAutoGainModuleId));
}

void WebAudioEffectsController::setPerformancePolicyMode(dalinira::PerformancePolicyMode mode) {
  if (policyMode_ == mode) return;
  policyMode_ = mode;
  if (policyMode_ == dalinira::PerformancePolicyMode::MemorySaver) {
    applyToAllWebViews();
  }
}

void WebAudioEffectsController::setPanelVisible(bool visible, const QString &activeSubpanelId) {
  if (panelVisible_ == visible && activeSubpanelId_ == activeSubpanelId) return;
  panelVisible_ = visible;
  activeSubpanelId_ = activeSubpanelId;
  if (!panelVisible_) {
    compressorMeterRequestPending_ = false;
    limiterMeterRequestPending_ = false;
  }
}

void WebAudioEffectsController::registerEngineView(dalinira::engine::EngineView *view, const QUrl &initialUrl) {
  if (!view) return;
  Page page;
  page.object = view;
  page.engine = view;
  registerPage(page, initialUrl);
}

void WebAudioEffectsController::registerPage(const Page &page, const QUrl &initialUrl) {
  QObject *object = page.object;
  if (!object || findPage(object)) return;
  pages_.push_back(page);
  if (qEnvironmentVariableIntValue("DALINIRA_FEATURE_DIAGNOSTICS") == 1) {
    qInfo().noquote() << "[AUDIO] page registered:" << object << "engine-view";
  }
  updateAudioPolicyForPage(page, initialUrl.isEmpty() ? pageUrl(page) : initialUrl);
  connect(object, &QObject::destroyed, this, [this, object] {
    bootstrapPages_.remove(object);
    prunePages();
  });
  const auto onLoadFinished = [this, object](bool ok) {
    if (!ok || !enabled_) return;
    // The document bootstrap should already have attached media; this only refreshes live state.
    if (const Page *known = findPage(object)) applyToPage(*known);
  };
  const auto onUrlChanged = [this, object](const QUrl &url) {
    if (const Page *known = findPage(object)) updateAudioPolicyForPage(*known, url);
  };
  // A page that starts producing sound gets its parameters again from the
  // browser: that may start the page's AudioContext, so media that is already
  // audible can run through the effects. No polling: the engine reports
  // audibility itself.
  const auto onAudibleChanged = [this, object](bool audible) {
    if (qEnvironmentVariableIsSet("DALINIRA_AUDIO_EFFECTS_TRACE")) {
      qInfo().noquote() << "[DaliNira DSP] page audible:" << audible << object;
    }
    if (!audible || !enabled_) return;
    const Page *known = findPage(object);
    if (!known) return;
    applyToPage(*known);
    // The first response can precede asynchronous AudioContext startup and
    // attachment. Read back once after startup, without polling or forcing a
    // rebuild; otherwise a working graph can keep reporting "no media".
    const QPointer<QObject> guardedView(object);
    const QUrl url = pageUrl(*known);
    const quint64 generation = masterEnableGeneration_;
    QTimer::singleShot(500, this, [this, guardedView, url, generation] {
      if (!guardedView || !enabled_ || generation != masterEnableGeneration_) return;
      const Page *current = findPage(guardedView);
      if (!current || pageUrl(*current) != url) return;
      const bool stillAudible = current->engine && current->engine->isAudible();
      if (stillAudible) applyToPage(*current);
    });
  };
  if (page.engine) {
    connect(page.engine, &dalinira::engine::EngineView::loadFinished, this, onLoadFinished);
    connect(page.engine, &dalinira::engine::EngineView::urlChanged, this, onUrlChanged);
    connect(page.engine, &dalinira::engine::EngineView::audibleChanged, this, onAudibleChanged);
  }
}

void WebAudioEffectsController::unregisterEngineView(dalinira::engine::EngineView *view) { unregisterPage(view); }

void WebAudioEffectsController::unregisterPage(const QObject *object) {
  if (!object) return;
  disconnect(object, nullptr, this, nullptr);
  bootstrapPages_.remove(object);
  pages_.erase(std::remove_if(pages_.begin(), pages_.end(), [object](const Page &page) {
    return page.object.isNull() || page.object == object;
  }), pages_.end());
}

const WebAudioEffectsController::Page *WebAudioEffectsController::findPage(const QObject *object) const {
  for (const Page &page : pages_)
    if (page.object && page.object == object) return &page;
  return nullptr;
}

void WebAudioEffectsController::prunePages() {
  pages_.erase(std::remove_if(pages_.begin(), pages_.end(), [](const Page &page) { return page.object.isNull(); }),
               pages_.end());
}

QUrl WebAudioEffectsController::pageUrl(const Page &page) {
  if (page.engine) return page.engine->url();
  return {};
}

bool WebAudioEffectsController::pageAlive(const Page &page) {
  return page.engine;
}

void WebAudioEffectsController::runInPage(const Page &page, dalinira::engine::AudioOperation operation,
                                          const QJsonObject &arguments, const QString &script,
                                          std::function<void(const QVariant &)> callback) {
  if (!pageAlive(page) || script.isEmpty()) return;
  ++diagnostics_.scriptsSent;
  diagnostics_.scriptBytesSent += quint64(script.size());
  page.engine->requestAudioOperation(operation, arguments, script, std::move(callback));
}

int WebAudioEffectsController::registeredPageCount() const {
  return static_cast<int>(std::count_if(pages_.cbegin(), pages_.cend(), [](const Page &page) { return !page.object.isNull(); }));
}

int WebAudioEffectsController::audioEnabledWebViewCount() const {
  return static_cast<int>(std::count_if(pages_.cbegin(), pages_.cend(), [](const Page &page) {
    return page.object && isAudioEligibleView(page.object, pageUrl(page));
  }));
}

int WebAudioEffectsController::activeGraphViewCount() const {
  return static_cast<int>(std::count_if(pages_.cbegin(), pages_.cend(), [](const Page &page) {
    return page.object && page.object->property("dalinira-audio-graph-active").toBool();
  }));
}

void WebAudioEffectsController::setEnabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  const quint64 generation = ++masterEnableGeneration_;
  persist();
  // Pages only carry the runtime while effects are on: install (or remove) the
  // document bootstrap for their future documents.
  prunePages();
  for (const Page &page : std::as_const(pages_)) {
    updateAudioPolicyForPage(page, pageUrl(page));
    if (page.engine) page.engine->refreshDocumentScripts();
  }
  if (enabled_) {
    // Deliver the runtime to the open documents once. YouTube and similar
    // players may replace their media element while the switch is being
    // clicked, so a short recovery window rescans (a small parameter script
    // that only re-delivers the runtime to a page that lost it).
    forceFullReapply_ = true;
    pendingEqualizerBands_.clear();
    for (const Page &page : std::as_const(pages_)) bootstrapPage(page);
    applyToAllWebViews();
    for (const int delayMs : {90, 300, 850}) {
      QTimer::singleShot(delayMs, this, [this, generation] {
        if (!enabled_ || generation != masterEnableGeneration_) return;
        forceFullReapply_ = true;
        pendingEqualizerBands_.clear();
        applyToAllWebViews();
      });
    }
  }
  else {
    applyTimer_.stop();
    pendingEqualizerBands_.clear();
    applyToAllWebViews();
  }
  if (qEnvironmentVariableIsSet("DALINIRA_AUDIO_EFFECTS_TRACE")) {
    qInfo().noquote() << "[DaliNira DSP] master requested:" << (enabled_ ? "enabled" : "disabled")
                      << "pages=" << pages_.size() << "bass=" << bassDb_ << "mid=" << midDb_;
  }
  emit stateChanged();
}

void WebAudioEffectsController::setPreampDb(double db) {
  const double next = std::clamp(db, kMinPreampDb, kMaxPreampDb);
  if (qFuzzyCompare(preampDb_ + 1.0, next + 1.0)) return;
  preampDb_ = next;
  pendingEqualizerBands_.clear();
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::resetOutput() {
  setPreampDb(0.0);
  persistTimer_.stop();
  persist();
}

void WebAudioEffectsController::setEqualizerBand(int index, double db) {
  if (index < 0 || index >= equalizerBands_.size()) return;
  const double next = std::clamp(db, kMinEqDb, kMaxEqDb);
  if (qFuzzyCompare(equalizerBands_[index] + 1.0, next + 1.0)) return;
  equalizerBands_[index] = next;
  // A pending full apply (another setting changed, no band recorded) already
  // carries this band; only an otherwise idle window may take the one-band path.
  if (!applyTimer_.isActive() || !pendingEqualizerBands_.isEmpty()) pendingEqualizerBands_.insert(index);
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::previewEqualizerBands(const QVector<double> &bands) {
  if (bands.size() != equalizerBands_.size()) return;
  QVector<double> normalized;
  normalized.reserve(bands.size());
  for (const double band : bands) normalized.append(finiteClamped(band, kMinEqDb, kMaxEqDb, 0.0));
  if (normalized == equalizerBands_) return;
  equalizerBands_ = normalized;
  // A preview is intentionally excluded from persistence.  It still uses the
  // existing Web/DALI graph and sends the complete curve in one coalesced pass.
  pendingEqualizerBands_.clear();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::commitEqualizerBands(const QVector<double> &bands) {
  if (bands.size() != equalizerBands_.size()) return;
  QVector<double> normalized;
  normalized.reserve(bands.size());
  for (const double band : bands) normalized.append(finiteClamped(band, kMinEqDb, kMaxEqDb, 0.0));
  const bool changed = normalized != equalizerBands_;
  equalizerBands_ = normalized;
  pendingEqualizerBands_.clear();
  // Tamam is the transaction boundary: flush, rather than leaving a timer
  // that could make a closed page look committed before it really is.
  persistTimer_.stop();
  persist();
  scheduleApply();
  if (changed) emit stateChanged();
}

void WebAudioEffectsController::setBassDb(double db) {
  const double next = std::clamp(db, kMinEqDb, kMaxEqDb);
  if (qFuzzyCompare(bassDb_ + 1.0, next + 1.0)) return;
  bassDb_ = next;
  pendingEqualizerBands_.clear();
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setMidDb(double db) {
  const double next = std::clamp(db, kMinEqDb, kMaxEqDb);
  if (qFuzzyCompare(midDb_ + 1.0, next + 1.0)) return;
  midDb_ = next;
  pendingEqualizerBands_.clear();
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setTrebleDb(double db) {
  const double next = std::clamp(db, kMinEqDb, kMaxEqDb);
  if (qFuzzyCompare(trebleDb_ + 1.0, next + 1.0)) return;
  trebleDb_ = next;
  pendingEqualizerBands_.clear();
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setStereoExpanderPercent(double percent) {
  const double next = std::clamp(percent, kMinStereoExpanderPercent, kMaxStereoExpanderPercent);
  if (qFuzzyCompare(stereoExpanderPercent_ + 1.0, next + 1.0)) return;
  stereoExpanderPercent_ = next;
  pendingEqualizerBands_.clear();
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setBalance(double value) {
  const double next = std::clamp(value, kMinBalance, kMaxBalance);
  if (qFuzzyCompare(balance_ + 1.0, next + 1.0)) return;
  balance_ = next;
  pendingEqualizerBands_.clear();
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setAcousticSpace(const QString &space) {
  struct AcousticPreset { const char *id; double bass; double mid; double treble; double stereo; };
  static constexpr AcousticPreset kPresets[] = {
      {"off", 0.0, 0.0, 0.0, 100.0}, {"small", 1.5, 0.5, -0.5, 110.0},
      {"medium", 2.5, 1.0, -1.0, 120.0}, {"large", 3.5, 1.2, -1.8, 132.0},
      {"hall", 4.5, 1.8, -2.5, 145.0},
  };
  const QString wanted = space.trimmed().toLower();
  const AcousticPreset *preset = &kPresets[0];
  for (const AcousticPreset &candidate : kPresets) {
    if (wanted == QLatin1String(candidate.id)) { preset = &candidate; break; }
  }
  const QString nextId = QLatin1String(preset->id);
  const bool changed = acousticSpace_ != nextId || bassDb_ != preset->bass || midDb_ != preset->mid
      || trebleDb_ != preset->treble || stereoExpanderPercent_ != preset->stereo;
  if (!changed) return;
  acousticSpace_ = nextId;
  pendingEqualizerBands_.clear();
  bassDb_ = preset->bass;
  midDb_ = preset->mid;
  trebleDb_ = preset->treble;
  stereoExpanderPercent_ = preset->stereo;
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::resetEqualizer() {
  bool changed = bassDb_ != 0.0 || midDb_ != 0.0 || trebleDb_ != 0.0 || stereoExpanderPercent_ != 100.0
      || balance_ != 0.0 || acousticSpace_ != QStringLiteral("off");
  for (double &band : equalizerBands_) {
    changed = changed || band != 0.0;
    band = 0.0;
  }
  bassDb_ = 0.0;
  midDb_ = 0.0;
  trebleDb_ = 0.0;
  stereoExpanderPercent_ = 100.0;
  balance_ = 0.0;
  acousticSpace_ = QStringLiteral("off");
  if (!changed) return;
  pendingEqualizerBands_.clear();
  persist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::resetEqualizerModule() {
  const bool changed = bassDb_ != 0.0 || midDb_ != 0.0 || trebleDb_ != 0.0
      || stereoExpanderPercent_ != 100.0 || balance_ != 0.0 || acousticSpace_ != QStringLiteral("off");
  if (!changed) return;
  pendingEqualizerBands_.clear();
  bassDb_ = 0.0;
  midDb_ = 0.0;
  trebleDb_ = 0.0;
  stereoExpanderPercent_ = 100.0;
  balance_ = 0.0;
  acousticSpace_ = QStringLiteral("off");
  persistTimer_.stop();
  persist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setModuleEnabled(const QString &moduleId, bool enabled) {
  const QString id = moduleId.trimmed().toLower();
  if (!moduleEnableIds().contains(id) || moduleEnabledStates_.value(id, false) == enabled) return;
  moduleEnabledStates_.insert(id, enabled);
  // An enable switch is an intentional, discrete user action.  Commit it
  // immediately so closing the effects tab or browser cannot lose it.
  persistTimer_.stop();
  persist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setReverbEnabled(bool enabled) {
  setModuleEnabled(QLatin1String(kReverbModuleId), enabled);
}

void WebAudioEffectsController::scheduleReverbStateChange(bool clearPreset) {
  if (clearPreset) reverbPreset_.clear();
  schedulePersist();
  // scheduleApply() deliberately does nothing while the master DSP is
  // bypassed.  The independent Reverb state remains stored and is sent with
  // the full configuration when the master switch comes back on.
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setReverbRoomSizeMs(double value) {
  const double next = std::clamp(value, kMinReverbRoomSizeMs, kMaxReverbRoomSizeMs);
  if (qFuzzyCompare(reverbRoomSizeMs_ + 1.0, next + 1.0) && reverbPreset_.isEmpty()) return;
  reverbRoomSizeMs_ = next;
  scheduleReverbStateChange(true);
}

void WebAudioEffectsController::setReverbDamping(double value) {
  const double next = std::clamp(value, kMinReverbDamping, kMaxReverbDamping);
  if (qFuzzyCompare(reverbDamping_ + 1.0, next + 1.0) && reverbPreset_.isEmpty()) return;
  reverbDamping_ = next;
  scheduleReverbStateChange(true);
}

void WebAudioEffectsController::setReverbWetDryDb(double value) {
  const double next = std::clamp(value, kMinReverbWetDryDb, kMaxReverbWetDryDb);
  if (qFuzzyCompare(reverbWetDryDb_ + 1.0, next + 1.0) && reverbPreset_.isEmpty()) return;
  reverbWetDryDb_ = next;
  scheduleReverbStateChange(true);
}

void WebAudioEffectsController::setReverbHfRatio(double value) {
  const double next = std::clamp(value, kMinReverbHfRatio, kMaxReverbHfRatio);
  if (qFuzzyCompare(reverbHfRatio_ + 1.0, next + 1.0) && reverbPreset_.isEmpty()) return;
  reverbHfRatio_ = next;
  scheduleReverbStateChange(true);
}

void WebAudioEffectsController::setReverbInputGainDb(double value) {
  const double next = std::clamp(value, kMinReverbInputGainDb, kMaxReverbInputGainDb);
  if (qFuzzyCompare(reverbInputGainDb_ + 1.0, next + 1.0) && reverbPreset_.isEmpty()) return;
  reverbInputGainDb_ = next;
  scheduleReverbStateChange(true);
}

void WebAudioEffectsController::applyReverbPreset(const QString &presetId) {
  const ReverbPresetDefinition *preset = reverbPresetDefinition(presetId);
  if (!preset) return;
  const QString id = QLatin1String(preset->id);
  const bool changed = reverbPreset_ != id
      || !qFuzzyCompare(reverbRoomSizeMs_ + 1.0, preset->roomSizeMs + 1.0)
      || !qFuzzyCompare(reverbDamping_ + 1.0, preset->damping + 1.0)
      || !qFuzzyCompare(reverbWetDryDb_ + 1.0, preset->wetDryDb + 1.0)
      || !qFuzzyCompare(reverbHfRatio_ + 1.0, preset->hfRatio + 1.0)
      || !qFuzzyCompare(reverbInputGainDb_ + 1.0, preset->inputGainDb + 1.0);
  if (!changed) return;
  reverbRoomSizeMs_ = preset->roomSizeMs;
  reverbDamping_ = preset->damping;
  reverbWetDryDb_ = preset->wetDryDb;
  reverbHfRatio_ = preset->hfRatio;
  reverbInputGainDb_ = preset->inputGainDb;
  reverbPreset_ = id;
  // A preset changes sound parameters only.  It must never silently turn the
  // module on; this is deliberately unlike the old renderer behavior.
  scheduleReverbStateChange(false);
}

void WebAudioEffectsController::resetReverb() {
  const bool changed = !qFuzzyCompare(reverbRoomSizeMs_ + 1.0, 1001.0)
      || !qFuzzyCompare(reverbDamping_ + 1.0, 1.5)
      || !qFuzzyCompare(reverbWetDryDb_ + 1.0, -9.0)
      || !qFuzzyCompare(reverbHfRatio_ + 1.0, 1.7)
      || !qFuzzyCompare(reverbInputGainDb_ + 1.0, 1.0)
      || !reverbPreset_.isEmpty();
  if (!changed) return;
  reverbRoomSizeMs_ = 1000.0;
  reverbDamping_ = 0.5;
  reverbWetDryDb_ = -10.0;
  reverbHfRatio_ = 0.7;
  reverbInputGainDb_ = 0.0;
  reverbPreset_.clear();
  // Reset intentionally does not touch moduleEnabledStates_["reverb"].
  scheduleReverbStateChange(false);
}

void WebAudioEffectsController::setCompressorEnabled(bool enabled) {
  setModuleEnabled(QLatin1String(kCompressorModuleId), enabled);
  if (!enabled) emit compressorGainReductionChanged(0.0, true);
}

void WebAudioEffectsController::scheduleCompressorStateChange(bool clearPreset) {
  if (clearPreset) compressorPreset_.clear();
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setCompressorThresholdDb(double value) {
  const double next = finiteClamped(value, kMinCompressorThresholdDb, kMaxCompressorThresholdDb, -20.0);
  if (qFuzzyCompare(compressorThresholdDb_ + 61.0, next + 61.0) && compressorPreset_.isEmpty()) return;
  compressorThresholdDb_ = next;
  scheduleCompressorStateChange(true);
}

void WebAudioEffectsController::setCompressorRatio(double value) {
  const double next = finiteClamped(value, kMinCompressorRatio, kMaxCompressorRatio, 4.0);
  if (qFuzzyCompare(compressorRatio_ + 1.0, next + 1.0) && compressorPreset_.isEmpty()) return;
  compressorRatio_ = next;
  scheduleCompressorStateChange(true);
}

void WebAudioEffectsController::setCompressorAttackMs(double value) {
  const double next = finiteClamped(value, kMinCompressorAttackMs, kMaxCompressorAttackMs, 10.0);
  if (qFuzzyCompare(compressorAttackMs_ + 1.0, next + 1.0) && compressorPreset_.isEmpty()) return;
  compressorAttackMs_ = next;
  scheduleCompressorStateChange(true);
}

void WebAudioEffectsController::setCompressorReleaseMs(double value) {
  const double next = finiteClamped(value, kMinCompressorReleaseMs, kMaxCompressorReleaseMs, 100.0);
  if (qFuzzyCompare(compressorReleaseMs_ + 1.0, next + 1.0) && compressorPreset_.isEmpty()) return;
  compressorReleaseMs_ = next;
  scheduleCompressorStateChange(true);
}

void WebAudioEffectsController::setCompressorMakeupDb(double value) {
  const double next = finiteClamped(value, kMinCompressorMakeupDb, kMaxCompressorMakeupDb, 0.0);
  if (qFuzzyCompare(compressorMakeupDb_ + 13.0, next + 13.0) && compressorPreset_.isEmpty()) return;
  compressorMakeupDb_ = next;
  scheduleCompressorStateChange(true);
}

void WebAudioEffectsController::setCompressorKneeDb(double value) {
  const double next = finiteClamped(value, kMinCompressorKneeDb, kMaxCompressorKneeDb, 3.0);
  if (qFuzzyCompare(compressorKneeDb_ + 1.0, next + 1.0) && compressorPreset_.isEmpty()) return;
  compressorKneeDb_ = next;
  scheduleCompressorStateChange(true);
}

void WebAudioEffectsController::applyCompressorPreset(const QString &presetId) {
  const CompressorPresetDefinition *preset = compressorPresetDefinition(presetId);
  if (!preset) return;
  const QString id = QLatin1String(preset->id);
  const bool changed = compressorPreset_ != id
      || !qFuzzyCompare(compressorThresholdDb_ + 61.0, preset->thresholdDb + 61.0)
      || !qFuzzyCompare(compressorRatio_ + 1.0, preset->ratio + 1.0)
      || !qFuzzyCompare(compressorAttackMs_ + 1.0, preset->attackMs + 1.0)
      || !qFuzzyCompare(compressorReleaseMs_ + 1.0, preset->releaseMs + 1.0)
      || !qFuzzyCompare(compressorMakeupDb_ + 13.0, preset->makeupDb + 13.0)
      || !qFuzzyCompare(compressorKneeDb_ + 1.0, preset->kneeDb + 1.0);
  if (!changed) return;
  compressorThresholdDb_ = preset->thresholdDb;
  compressorRatio_ = preset->ratio;
  compressorAttackMs_ = preset->attackMs;
  compressorReleaseMs_ = preset->releaseMs;
  compressorMakeupDb_ = preset->makeupDb;
  compressorKneeDb_ = preset->kneeDb;
  compressorPreset_ = id;
  // Presets only change parameters; the module switch remains user-owned.
  scheduleCompressorStateChange(false);
}

void WebAudioEffectsController::resetCompressor() {
  const bool changed = !qFuzzyCompare(compressorThresholdDb_ + 61.0, 41.0)
      || !qFuzzyCompare(compressorRatio_ + 1.0, 5.0)
      || !qFuzzyCompare(compressorAttackMs_ + 1.0, 11.0)
      || !qFuzzyCompare(compressorReleaseMs_ + 1.0, 101.0)
      || !qFuzzyCompare(compressorMakeupDb_ + 13.0, 13.0)
      || !qFuzzyCompare(compressorKneeDb_ + 1.0, 4.0)
      || !compressorPreset_.isEmpty();
  if (!changed) return;
  compressorThresholdDb_ = -20.0;
  compressorRatio_ = 4.0;
  compressorAttackMs_ = 10.0;
  compressorReleaseMs_ = 100.0;
  compressorMakeupDb_ = 0.0;
  compressorKneeDb_ = 3.0;
  compressorPreset_.clear();
  // Reset is isolated from enabled/global/output/EQ/Reverb state.
  scheduleCompressorStateChange(false);
}

void WebAudioEffectsController::setLimiterEnabled(bool enabled) {
  setModuleEnabled(QLatin1String(kLimiterModuleId), enabled);
  if (!enabled) emit limiterReductionChanged(0.0, true);
}

void WebAudioEffectsController::scheduleLimiterStateChange(bool clearPreset) {
  if (clearPreset) limiterPreset_.clear();
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setLimiterCeilingDb(double value) {
  const double next = finiteClamped(value, kMinLimiterCeilingDb, kMaxLimiterCeilingDb, -0.3);
  if (qFuzzyCompare(limiterCeilingDb_ + 13.0, next + 13.0) && limiterPreset_.isEmpty()) return;
  limiterCeilingDb_ = next;
  scheduleLimiterStateChange(true);
}

void WebAudioEffectsController::setLimiterReleaseMs(double value) {
  const double next = finiteClamped(value, kMinLimiterReleaseMs, kMaxLimiterReleaseMs, 50.0);
  if (qFuzzyCompare(limiterReleaseMs_ + 1.0, next + 1.0) && limiterPreset_.isEmpty()) return;
  limiterReleaseMs_ = next;
  scheduleLimiterStateChange(true);
}

void WebAudioEffectsController::setLimiterLookaheadMs(double value) {
  const double next = finiteClamped(value, kMinLimiterLookaheadMs, kMaxLimiterLookaheadMs, 5.0);
  if (qFuzzyCompare(limiterLookaheadMs_ + 1.0, next + 1.0) && limiterPreset_.isEmpty()) return;
  limiterLookaheadMs_ = next;
  scheduleLimiterStateChange(true);
}

void WebAudioEffectsController::setLimiterGainDb(double value) {
  const double next = finiteClamped(value, kMinLimiterGainDb, kMaxLimiterGainDb, 0.0);
  if (qFuzzyCompare(limiterGainDb_ + 13.0, next + 13.0) && limiterPreset_.isEmpty()) return;
  limiterGainDb_ = next;
  scheduleLimiterStateChange(true);
}

void WebAudioEffectsController::applyLimiterPreset(const QString &presetId) {
  const LimiterPresetDefinition *preset = limiterPresetDefinition(presetId);
  if (!preset) return;
  const QString id = QLatin1String(preset->id);
  const bool changed = limiterPreset_ != id
      || !qFuzzyCompare(limiterCeilingDb_ + 13.0, preset->ceilingDb + 13.0)
      || !qFuzzyCompare(limiterReleaseMs_ + 1.0, preset->releaseMs + 1.0)
      || !qFuzzyCompare(limiterLookaheadMs_ + 1.0, preset->lookaheadMs + 1.0)
      || !qFuzzyCompare(limiterGainDb_ + 13.0, preset->gainDb + 13.0);
  if (!changed) return;
  limiterCeilingDb_ = preset->ceilingDb;
  limiterReleaseMs_ = preset->releaseMs;
  limiterLookaheadMs_ = preset->lookaheadMs;
  limiterGainDb_ = preset->gainDb;
  limiterPreset_ = id;
  // Presets never own the module switch.
  scheduleLimiterStateChange(false);
}

void WebAudioEffectsController::resetLimiter() {
  const bool changed = !qFuzzyCompare(limiterCeilingDb_ + 13.0, 12.7)
      || !qFuzzyCompare(limiterReleaseMs_ + 1.0, 51.0)
      || !qFuzzyCompare(limiterLookaheadMs_ + 1.0, 6.0)
      || !qFuzzyCompare(limiterGainDb_ + 13.0, 13.0)
      || !limiterPreset_.isEmpty();
  if (!changed) return;
  limiterCeilingDb_ = -0.3;
  limiterReleaseMs_ = 50.0;
  limiterLookaheadMs_ = 5.0;
  limiterGainDb_ = 0.0;
  limiterPreset_.clear();
  // Reset is isolated from master/output/EQ/Reverb/Compressor state.
  scheduleLimiterStateChange(false);
}

void WebAudioEffectsController::setBassEnhancerEnabled(bool enabled) {
  setModuleEnabled(QLatin1String(kBassEnhancerModuleId), enabled);
}

void WebAudioEffectsController::scheduleBassEnhancerStateChange(bool clearDeep) {
  if (clearDeep) bassEnhancerDeep_ = false;
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setBassEnhancerFrequencyHz(double value) {
  const double next = finiteClamped(value, kMinBassEnhancerFrequencyHz, kMaxBassEnhancerFrequencyHz, 80.0);
  if (qFuzzyCompare(bassEnhancerFrequencyHz_ + 1.0, next + 1.0) && !bassEnhancerDeep_) return;
  bassEnhancerFrequencyHz_ = next;
  scheduleBassEnhancerStateChange(true);
}

void WebAudioEffectsController::setBassEnhancerGainDb(double value) {
  const double next = finiteClamped(value, kMinBassEnhancerGainDb, kMaxBassEnhancerGainDb, 6.0);
  if (qFuzzyCompare(bassEnhancerGainDb_ + 1.0, next + 1.0) && !bassEnhancerDeep_) return;
  bassEnhancerGainDb_ = next;
  scheduleBassEnhancerStateChange(true);
}

void WebAudioEffectsController::setBassEnhancerHarmonicsPercent(double value) {
  const double next = finiteClamped(value, kMinBassEnhancerHarmonicsPercent,
                                    kMaxBassEnhancerHarmonicsPercent, 50.0);
  if (qFuzzyCompare(bassEnhancerHarmonicsPercent_ + 1.0, next + 1.0) && !bassEnhancerDeep_) return;
  bassEnhancerHarmonicsPercent_ = next;
  scheduleBassEnhancerStateChange(true);
}

void WebAudioEffectsController::setBassEnhancerWidth(double value) {
  const double next = finiteClamped(value, kMinBassEnhancerWidth, kMaxBassEnhancerWidth, 1.5);
  if (qFuzzyCompare(bassEnhancerWidth_ + 1.0, next + 1.0) && !bassEnhancerDeep_) return;
  bassEnhancerWidth_ = next;
  scheduleBassEnhancerStateChange(true);
}

void WebAudioEffectsController::setBassEnhancerMixPercent(double value) {
  const double next = finiteClamped(value, kMinBassEnhancerMixPercent, kMaxBassEnhancerMixPercent, 50.0);
  if (qFuzzyCompare(bassEnhancerMixPercent_ + 1.0, next + 1.0) && !bassEnhancerDeep_) return;
  bassEnhancerMixPercent_ = next;
  scheduleBassEnhancerStateChange(true);
}

void WebAudioEffectsController::applyBassEnhancerDeep() {
  const bool changed = !bassEnhancerDeep_
      || !qFuzzyCompare(bassEnhancerFrequencyHz_ + 1.0, 69.0)
      || !qFuzzyCompare(bassEnhancerGainDb_ + 1.0, 18.5)
      || !qFuzzyCompare(bassEnhancerHarmonicsPercent_ + 1.0, 15.0)
      || !qFuzzyCompare(bassEnhancerWidth_ + 1.0, 2.2)
      || !qFuzzyCompare(bassEnhancerMixPercent_ + 1.0, 83.0);
  if (!changed) return;
  bassEnhancerFrequencyHz_ = 68.0;
  bassEnhancerGainDb_ = 17.5;
  bassEnhancerHarmonicsPercent_ = 14.0;
  bassEnhancerWidth_ = 1.2;
  bassEnhancerMixPercent_ = 82.0;
  bassEnhancerDeep_ = true;
  // The legacy preset auto-enabled the module; Stage 6 explicitly keeps the
  // independently persisted module switch unchanged.
  scheduleBassEnhancerStateChange(false);
}

void WebAudioEffectsController::resetBassEnhancer() {
  const bool changed = !qFuzzyCompare(bassEnhancerFrequencyHz_ + 1.0, 81.0)
      || !qFuzzyCompare(bassEnhancerGainDb_ + 1.0, 7.0)
      || !qFuzzyCompare(bassEnhancerHarmonicsPercent_ + 1.0, 51.0)
      || !qFuzzyCompare(bassEnhancerWidth_ + 1.0, 2.5)
      || !qFuzzyCompare(bassEnhancerMixPercent_ + 1.0, 51.0)
      || bassEnhancerDeep_;
  if (!changed) return;
  bassEnhancerFrequencyHz_ = 80.0;
  bassEnhancerGainDb_ = 6.0;
  bassEnhancerHarmonicsPercent_ = 50.0;
  bassEnhancerWidth_ = 1.5;
  bassEnhancerMixPercent_ = 50.0;
  bassEnhancerDeep_ = false;
  // Reset owns only Bass Enhancer parameters and its Deep preset selection.
  scheduleBassEnhancerStateChange(false);
}

void WebAudioEffectsController::setAutoGainEnabled(bool enabled) {
  setModuleEnabled(QLatin1String(kAutoGainModuleId), enabled);
}

void WebAudioEffectsController::scheduleAutoGainStateChange() {
  schedulePersist();
  scheduleApply();
  emit stateChanged();
}

void WebAudioEffectsController::setAutoGainTargetDbfs(double value) {
  const double next = finiteClamped(value, kMinAutoGainTargetDbfs, kMaxAutoGainTargetDbfs, -14.0);
  if (qFuzzyCompare(autoGainTargetDbfs_ + 25.0, next + 25.0)) return;
  autoGainTargetDbfs_ = next;
  // The legacy generic knob path retains lastPreset/speed on manual edits.
  scheduleAutoGainStateChange();
}

void WebAudioEffectsController::setAutoGainMaxGainDb(double value) {
  const double next = finiteClamped(value, kMinAutoGainMaxGainDb, kMaxAutoGainMaxGainDb, 12.0);
  if (qFuzzyCompare(autoGainMaxGainDb_ + 1.0, next + 1.0)) return;
  autoGainMaxGainDb_ = next;
  scheduleAutoGainStateChange();
}

void WebAudioEffectsController::applyAutoGainPreset(const QString &presetId) {
  const AutoGainPresetDefinition *preset = autoGainPresetDefinition(presetId);
  if (!preset) return;
  const QString id = QString::fromLatin1(preset->id);
  const QString speed = QString::fromLatin1(preset->speed);
  const bool changed = autoGainPreset_ != id || autoGainSpeed_ != speed
      || !qFuzzyCompare(autoGainTargetDbfs_ + 25.0, preset->targetDbfs + 25.0)
      || !qFuzzyCompare(autoGainMaxGainDb_ + 1.0, preset->maxGainDb + 1.0);
  if (!changed) return;
  autoGainTargetDbfs_ = preset->targetDbfs;
  autoGainMaxGainDb_ = preset->maxGainDb;
  autoGainSpeed_ = speed;
  autoGainPreset_ = id;
  // Stage 7 intentionally overrides the legacy UI's auto-enable behavior.
  scheduleAutoGainStateChange();
}

void WebAudioEffectsController::resetAutoGain() {
  const bool changed = !qFuzzyCompare(autoGainTargetDbfs_ + 25.0, 11.0)
      || !qFuzzyCompare(autoGainMaxGainDb_ + 1.0, 13.0)
      || autoGainSpeed_ != QStringLiteral("medium") || autoGainPreset_ != QStringLiteral("balanced");
  if (!changed) return;
  autoGainTargetDbfs_ = -14.0;
  autoGainMaxGainDb_ = 12.0;
  autoGainSpeed_ = QStringLiteral("medium");
  autoGainPreset_ = QStringLiteral("balanced");
  // Reset owns only Auto Gain user parameters; enabled/master/other modules stay untouched.
  scheduleAutoGainStateChange();
}

void WebAudioEffectsController::applyToAllWebViews() {
  prunePages();
  for (const Page &page : std::as_const(pages_))
    if (page.engine) page.engine->configureAudioBootstrap(audioConfiguration(true), authorizedLocalPlayer(page.object, pageUrl(page)));
  if (enabled_ && pendingEqualizerBands_.size() == 1) {
    const int index = *pendingEqualizerBands_.cbegin();
    pendingEqualizerBands_.clear();
    for (const Page &page : std::as_const(pages_)) applyEqualizerBandToPage(page, index);
    return;
  }
  pendingEqualizerBands_.clear();
  for (const Page &page : std::as_const(pages_)) applyToPage(page);
  forceFullReapply_ = false;
}

void WebAudioEffectsController::persist() {
  if (!persistenceEnabled_) return;
  QSettings settings;
  settings.setValue(QStringLiteral("audioEffects/web/global/enabled"), enabled_);
  settings.setValue(QStringLiteral("audioEffects/web/output/preampDb"), preampDb_);
  for (int index = 0; index < equalizerBands_.size(); ++index) {
    settings.setValue(QStringLiteral("audioEffects/web/equalizer/band%1").arg(index), equalizerBands_[index]);
  }
  settings.setValue(QStringLiteral("audioEffects/web/equalizer/bassDb"), bassDb_);
  settings.setValue(QStringLiteral("audioEffects/web/equalizer/midDb"), midDb_);
  settings.setValue(QStringLiteral("audioEffects/web/equalizer/trebleDb"), trebleDb_);
  settings.setValue(QStringLiteral("audioEffects/web/equalizer/stereoExpanderPercent"), stereoExpanderPercent_);
  settings.setValue(QStringLiteral("audioEffects/web/equalizer/balance"), balance_);
  settings.setValue(QStringLiteral("audioEffects/web/equalizer/acousticSpace"), acousticSpace_);
  for (auto state = moduleEnabledStates_.cbegin(); state != moduleEnabledStates_.cend(); ++state) {
    settings.setValue(QStringLiteral("audioEffects/web/%1/enabled").arg(state.key()), state.value());
  }
  settings.setValue(QStringLiteral("audioEffects/web/reverb/roomSizeMs"), reverbRoomSizeMs_);
  settings.setValue(QStringLiteral("audioEffects/web/reverb/damping"), reverbDamping_);
  settings.setValue(QStringLiteral("audioEffects/web/reverb/wetDryDb"), reverbWetDryDb_);
  settings.setValue(QStringLiteral("audioEffects/web/reverb/hfRatio"), reverbHfRatio_);
  settings.setValue(QStringLiteral("audioEffects/web/reverb/inputGainDb"), reverbInputGainDb_);
  settings.setValue(QStringLiteral("audioEffects/web/reverb/preset"), reverbPreset_);
  settings.setValue(QStringLiteral("audioEffects/web/compressor/thresholdDb"), compressorThresholdDb_);
  settings.setValue(QStringLiteral("audioEffects/web/compressor/ratio"), compressorRatio_);
  settings.setValue(QStringLiteral("audioEffects/web/compressor/attackMs"), compressorAttackMs_);
  settings.setValue(QStringLiteral("audioEffects/web/compressor/releaseMs"), compressorReleaseMs_);
  settings.setValue(QStringLiteral("audioEffects/web/compressor/makeupDb"), compressorMakeupDb_);
  settings.setValue(QStringLiteral("audioEffects/web/compressor/kneeDb"), compressorKneeDb_);
  settings.setValue(QStringLiteral("audioEffects/web/compressor/preset"), compressorPreset_);
  settings.setValue(QStringLiteral("audioEffects/web/limiter/ceilingDb"), limiterCeilingDb_);
  settings.setValue(QStringLiteral("audioEffects/web/limiter/releaseMs"), limiterReleaseMs_);
  settings.setValue(QStringLiteral("audioEffects/web/limiter/lookaheadMs"), limiterLookaheadMs_);
  settings.setValue(QStringLiteral("audioEffects/web/limiter/gainDb"), limiterGainDb_);
  settings.setValue(QStringLiteral("audioEffects/web/limiter/preset"), limiterPreset_);
  settings.setValue(QStringLiteral("audioEffects/web/bassEnhancer/frequencyHz"), bassEnhancerFrequencyHz_);
  settings.setValue(QStringLiteral("audioEffects/web/bassEnhancer/gainDb"), bassEnhancerGainDb_);
  settings.setValue(QStringLiteral("audioEffects/web/bassEnhancer/harmonics"), bassEnhancerHarmonicsPercent_);
  settings.setValue(QStringLiteral("audioEffects/web/bassEnhancer/width"), bassEnhancerWidth_);
  settings.setValue(QStringLiteral("audioEffects/web/bassEnhancer/mix"), bassEnhancerMixPercent_);
  settings.setValue(QStringLiteral("audioEffects/web/bassEnhancer/deep"), bassEnhancerDeep_);
  settings.setValue(QStringLiteral("audioEffects/web/autoGain/targetDbfs"), autoGainTargetDbfs_);
  settings.setValue(QStringLiteral("audioEffects/web/autoGain/maxGainDb"), autoGainMaxGainDb_);
  settings.setValue(QStringLiteral("audioEffects/web/autoGain/speed"), autoGainSpeed_);
  settings.setValue(QStringLiteral("audioEffects/web/autoGain/preset"), autoGainPreset_);
  settings.sync();
}

void WebAudioEffectsController::schedulePersist() {
  persistTimer_.start();
}

void WebAudioEffectsController::scheduleApply() {
  if (!enabled_) return;
  applyTimer_.start();
}

bool WebAudioEffectsController::validateDaliModule(const QByteArray &bytes, QString *error) {
  const auto fail = [error](const char *reason) {
    if (error) *error = QString::fromLatin1(reason);
    return false;
  };
  if (bytes.isEmpty()) return fail("empty module");
  if (bytes.size() > kMaxDaliModuleBytes) return fail("module is unreasonably large");
  if (bytes.contains('\0')) return fail("binary data in module");
  QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
  const QString text = decoder.decode(bytes);
  if (decoder.hasError()) return fail("module is not valid UTF-8");
  // The compiler's signature and version: the runtime parses what this
  // compiler version emits (see browser/scripts/compile-dali-preset.js).
  const QString head = text.left(512);
  if (!head.contains(QStringLiteral("// Generated by dali-lang compiler"))) return fail("not a DALI compiled module");
  if (!head.contains(QStringLiteral("// Generated by dali-lang compiler (v0)"))) return fail("unsupported DALI compiler version");
  // A module ends with its export table; a cut file would break the whole
  // runtime script it is embedded in.
  const QString trimmed = text.trimmed();
  if (!trimmed.contains(QStringLiteral("module.exports = {")) || !trimmed.contains(QStringLiteral("buildGraph:"))
      || !trimmed.endsWith(QStringLiteral("};"))) {
    return fail("truncated or malformed module (no export table)");
  }
  if (error) error->clear();
  return true;
}

QString WebAudioEffectsController::moduleSource(ModuleIndex index) const {
  DaliModule &module = modules_[index];
  if (module.loaded) return module.source;
  // Read once per process: a missing or invalid module is not retried at
  // every page event, and never reaches a page.
  module.loaded = true;
  ++diagnostics_.moduleLoads;
  const QString path = resolveDaliModulePath(QString::fromLatin1(module.relativePath));
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxDaliModuleBytes) {
    ++diagnostics_.moduleRejects;
    qWarning().noquote() << "[DaliNira DSP] DALI module unavailable:" << path;
    return {};
  }
  const QByteArray bytes = file.read(kMaxDaliModuleBytes + 1);
  QString reason;
  if (!validateDaliModule(bytes, &reason)) {
    ++diagnostics_.moduleRejects;
    qWarning().noquote() << "[DaliNira DSP] DALI module rejected:" << path << "-" << reason;
    return {};
  }
  module.source = QString::fromUtf8(bytes);
  if (qEnvironmentVariableIntValue("DALINIRA_FEATURE_DIAGNOSTICS") == 1) {
    qInfo().noquote() << "[AUDIO] DALI module loaded:" << module.relativePath << module.source.size() << "chars";
  }
  return module.source;
}

QJsonObject WebAudioEffectsController::audioConfiguration(bool bootstrap) const {
  Q_UNUSED(bootstrap);
  const QJsonObject reverbConfig{
      {QStringLiteral("enabled"), reverbEnabled()},
      {QStringLiteral("roomSizeMs"), reverbRoomSizeMs_},
      {QStringLiteral("damping"), reverbDamping_},
      {QStringLiteral("wetDryDb"), reverbWetDryDb_},
      {QStringLiteral("hfRatio"), reverbHfRatio_},
      {QStringLiteral("inputGainDb"), reverbInputGainDb_},
  };
  const QJsonObject compressorConfig{
      {QStringLiteral("enabled"), compressorEnabled()},
      {QStringLiteral("thresholdDb"), compressorThresholdDb_},
      {QStringLiteral("ratio"), compressorRatio_},
      {QStringLiteral("attackMs"), compressorAttackMs_},
      {QStringLiteral("releaseMs"), compressorReleaseMs_},
      {QStringLiteral("makeupDb"), compressorMakeupDb_},
      {QStringLiteral("kneeDb"), compressorKneeDb_},
  };
  QJsonObject limiterConfig{
      {QStringLiteral("enabled"), limiterEnabled()},
      {QStringLiteral("ceilingDb"), limiterCeilingDb_},
      {QStringLiteral("releaseMs"), limiterReleaseMs_},
      {QStringLiteral("lookaheadMs"), limiterLookaheadMs_},
      {QStringLiteral("gainDb"), limiterGainDb_},
  };
  const QJsonObject bassEnhancerConfig{
      {QStringLiteral("enabled"), bassEnhancerEnabled()},
      {QStringLiteral("frequencyHz"), bassEnhancerFrequencyHz_},
      {QStringLiteral("gainDb"), bassEnhancerGainDb_},
      {QStringLiteral("harmonicsPercent"), bassEnhancerHarmonicsPercent_},
      {QStringLiteral("width"), bassEnhancerWidth_},
      {QStringLiteral("mixPercent"), bassEnhancerMixPercent_},
      {QStringLiteral("deep"), bassEnhancerDeep_},
  };
  const QJsonObject autoGainConfig{
      {QStringLiteral("enabled"), autoGainEnabled()},
      {QStringLiteral("targetDbfs"), autoGainTargetDbfs_},
      {QStringLiteral("maxGainDb"), autoGainMaxGainDb_},
      {QStringLiteral("speed"), autoGainSpeed_},
      {QStringLiteral("preset"), autoGainPreset_},
  };
  const QString policyModeStr = policyMode_ == dalinira::PerformancePolicyMode::MemorySaver
      ? QStringLiteral("memory_saver")
      : (policyMode_ == dalinira::PerformancePolicyMode::MaximumPerformance
             ? QStringLiteral("maximum_performance")
             : QStringLiteral("balanced"));
  const auto rounded = [](double value) { return QString::number(value, 'f', 2).toDouble(); };
  QJsonArray bands;
  for (double value : equalizerBands_) bands.append(value);
  return {{"enabled", enabled_}, {"forceRefresh", forceFullReapply_},
    {"outputPreampDb", rounded(preampDb_)}, {"bands", bands}, {"eqActive", isEqualizerActive()},
    {"bassDb", rounded(bassDb_)}, {"midDb", rounded(midDb_)}, {"trebleDb", rounded(trebleDb_)},
    {"toneActive", isToneActive()}, {"stereoExpanderPercent", rounded(stereoExpanderPercent_)},
    {"balance", rounded(balance_)}, {"spatialActive", isSpatialActive()},
    {"reverb", reverbConfig}, {"compressor", compressorConfig}, {"limiter", limiterConfig},
    {"bassEnhancer", bassEnhancerConfig}, {"autoGain", autoGainConfig},
    {"policyMode", policyModeStr}, {"panelVisible", panelVisible_}, {"activeSubpanel", activeSubpanelId_}};
}

QString WebAudioEffectsController::parameterUpdateScript() const {
  const QString enabledJson = enabled_ ? QStringLiteral("true") : QStringLiteral("false");
  const QString forceRefreshJson = forceFullReapply_ ? QStringLiteral("true") : QStringLiteral("false");
  const QJsonObject config = audioConfiguration(false);
  const QString reverbConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("reverb")).toObject()).toJson(QJsonDocument::Compact));
  const QString compressorConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("compressor")).toObject()).toJson(QJsonDocument::Compact));
  const QString limiterConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("limiter")).toObject()).toJson(QJsonDocument::Compact));
  const QString bassEnhancerConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("bassEnhancer")).toObject()).toJson(QJsonDocument::Compact));
  const QString autoGainConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("autoGain")).toObject()).toJson(QJsonDocument::Compact));
  const QString policyModeStr = config.value(QStringLiteral("policyMode")).toString();

  return QStringLiteral(R"JS(
(function() {
  try {
    const enabled = %1;
    const cfg = {
      outputPreampDb: %2,
      bands: %3,
      eqActive: %4,
      bassDb: %5,
      midDb: %6,
      trebleDb: %7,
      toneActive: %8,
      stereoExpanderPercent: %9,
      balance: %10,
      spatialActive: %11,
      reverb: %12,
      compressor: %13,
      limiter: %14,
      bassEnhancer: %15,
      autoGain: %16,
      policyMode: '%17',
      panelVisible: %18,
      activeSubpanel: '%19',
      forceRefresh: %20
    };
    const root = window.__DALINIRA_WEB_DALI_OUTPUT__;
    if (!root || !root.processMedia) {
      return { ok: false, enabled: enabled, mediaCount: 0, sampleRates: [], moduleLoaded: false, needsBootstrap: enabled };
    }
    const fullCfg = Object.assign(cfg, { enabled: enabled });
    if (enabled && fullCfg.forceRefresh && root.forceActivate) {
      return root.forceActivate(fullCfg);
    }
    const hasActiveGraph = !!(root.graphList && root.graphList.size > 0
      && Array.from(root.graphList).some(function(graph) { return graph && graph.graph && !graph.bypass && graph.runtimeGain; }));
    if (enabled && hasActiveGraph && root.applyActiveParams) {
      return root.applyActiveParams(fullCfg);
    }
    return root.processMedia(fullCfg);
  } catch (error) {
    return { ok: false, enabled: %1, mediaCount: 0, sampleRates: [], moduleLoaded: false,
             error: String(error && error.message ? error.message : error), needsBootstrap: %1 };
  }
})()
)JS")
      .arg(enabledJson)
      .arg(QString::number(preampDb_, 'f', 2))
      .arg(jsonNumberArray(equalizerBands_))
      .arg(isEqualizerActive() ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(QString::number(bassDb_, 'f', 2))
      .arg(QString::number(midDb_, 'f', 2))
      .arg(QString::number(trebleDb_, 'f', 2))
      .arg(isToneActive() ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(QString::number(stereoExpanderPercent_, 'f', 2))
      .arg(QString::number(balance_, 'f', 2))
      .arg(isSpatialActive() ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(reverbConfigJson)
      .arg(compressorConfigJson)
      .arg(limiterConfigJson)
      .arg(bassEnhancerConfigJson)
      .arg(autoGainConfigJson)
      .arg(policyModeStr)
      .arg(panelVisible_ ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(activeSubpanelId_)
      .arg(forceRefreshJson);
}

QString WebAudioEffectsController::equalizerBandUpdateScript(int index) const {
  if (index < 0 || index >= equalizerBands_.size()) return {};
  return QStringLiteral(R"JS(
(function() {
  try {
    const index = %1;
    const value = %2;
    const root = window.__DALINIRA_WEB_DALI_OUTPUT__;
    if (!root || !root.graphList || !root.smoothParam) return;
    // Media events and replacement elements use this configuration too.
    if (root.currentConfig && root.currentConfig.bands) root.currentConfig.bands[index] = value;
    for (const graph of root.graphList) {
      if (!graph || graph.bypass) continue;
      if (!graph.eqBandNodes || graph.eqBandNodes.length === 0) {
        if (root.currentConfig && root.applyActiveParams) {
          root.applyActiveParams(root.currentConfig);
        }
        continue;
      }
      const band = graph.eqBandNodes[index];
      if (!band || !band.gain) continue;
      const prior = graph._daliniraBands || (graph._daliniraBands = []);
      if (Number.isFinite(prior[index]) && Math.abs(prior[index] - value) < 0.0001) continue;
      prior[index] = value;
      root.smoothParam(band.gain, value, graph.ctx, 0.140);
    }
  } catch (_) {}
})()
)JS")
      .arg(index)
      .arg(QString::number(equalizerBands_[index], 'f', 2));
}

QString WebAudioEffectsController::injectionScript(const QUrl &localPlayer) const {
  const QString key = parameterUpdateScript();
  if (injectionScriptCache_.isEmpty() || key != injectionScriptKey_) {
    injectionScriptCache_ = buildInjectionScript();
    injectionScriptKey_ = key;
  }
  if (localPlayer.isEmpty()) return injectionScriptCache_;
  QString script = injectionScriptCache_;
  script.replace(QStringLiteral("const nativeLocalPlayer = null;"),
      QStringLiteral("const nativeLocalPlayer = %1;").arg(jsonLiteral(localPlayer.toString(QUrl::FullyEncoded))));
  return script;
}

QString WebAudioEffectsController::buildInjectionScript() const {
  ++diagnostics_.injectionBuilds;
  const QString outputModuleSource = daliModuleSource();
  const QString eqModuleSource = daliEqModuleSource();
  const QString compressorModuleSource = daliCompressorModuleSource();
  const QString limiterModuleSource = daliLimiterModuleSource();
  const QString bassEnhancerModuleSource = daliBassEnhancerModuleSource();
  const QString autoGainModuleSource = daliAutoGainModuleSource();
  const QString outputModuleJson = jsonLiteral(outputModuleSource);
  const QString eqModuleJson = jsonLiteral(eqModuleSource);
  const QString compressorModuleJson = jsonLiteral(compressorModuleSource);
  const QString limiterModuleJson = jsonLiteral(limiterModuleSource);
  const QString bassEnhancerModuleJson = jsonLiteral(bassEnhancerModuleSource);
  const QString autoGainModuleJson = jsonLiteral(autoGainModuleSource);
  const QString enabledJson = enabled_ ? QStringLiteral("true") : QStringLiteral("false");
  const QJsonObject config = audioConfiguration(true);
  const QString reverbConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("reverb")).toObject()).toJson(QJsonDocument::Compact));
  const QString compressorConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("compressor")).toObject()).toJson(QJsonDocument::Compact));
  const QString limiterConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("limiter")).toObject()).toJson(QJsonDocument::Compact));
  const QString bassEnhancerConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("bassEnhancer")).toObject()).toJson(QJsonDocument::Compact));
  const QString autoGainConfigJson = QString::fromUtf8(QJsonDocument(config.value(QStringLiteral("autoGain")).toObject()).toJson(QJsonDocument::Compact));
  const QString policyModeStr = config.value(QStringLiteral("policyMode")).toString();
  const QString supportedDomainsJson = QString::fromUtf8(
      QJsonDocument(QJsonArray::fromStringList(dalinira::audio::supportedAudioPlatformDomains()))
          .toJson(QJsonDocument::Compact));

  return QString::fromUtf8(kDaliNiraAudioRuntime)
      .arg(outputModuleJson)
      .arg(eqModuleJson)
      .arg(enabledJson)
      .arg(QString::number(preampDb_, 'f', 2))
      .arg(jsonNumberArray(equalizerBands_))
      .arg(isEqualizerActive() ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(QString::number(bassDb_, 'f', 2))
      .arg(QString::number(midDb_, 'f', 2))
      .arg(QString::number(trebleDb_, 'f', 2))
      .arg(isToneActive() ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(QString::number(stereoExpanderPercent_, 'f', 2))
      .arg(compressorModuleJson)
      .arg(QString::number(balance_, 'f', 2))
      .arg(isSpatialActive() ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(limiterModuleJson)
      .arg(reverbConfigJson)
      .arg(bassEnhancerModuleJson)
      .arg(compressorConfigJson)
      .arg(autoGainModuleJson)
      .arg(limiterConfigJson)
      .arg(bassEnhancerConfigJson)
      .arg(autoGainConfigJson)
      .arg(policyModeStr)
      .arg(panelVisible_ ? QStringLiteral("true") : QStringLiteral("false"))
      .arg(activeSubpanelId_)
      .arg(outputModuleSource)
      .arg(supportedDomainsJson)
      .arg(QStringLiteral("null"));
}

namespace {
QString reductionMeterScript(bool limiter) {
  return QStringLiteral(R"JS(
(function() {
  try {
    const root = window.__DALINIRA_WEB_DALI_OUTPUT__;
    if (!root || !root.graphList) return { available: false, reductionDb: 0, activeGraphs: 0 };
    let reductionDb = 0;
    let activeGraphs = 0;
    for (const graph of root.graphList) {
      if (!graph || graph.bypass || !graph.%1 || !graph.%2) continue;
      const reduction = Number(graph.%2.reduction);
      if (!Number.isFinite(reduction)) continue;
      reductionDb = Math.min(reductionDb, reduction);
      activeGraphs += 1;
    }
    return { available: activeGraphs > 0, reductionDb: reductionDb, activeGraphs: activeGraphs };
  } catch (_) {
    return { available: false, reductionDb: 0, activeGraphs: 0 };
  }
})()
)JS").arg(limiter ? QStringLiteral("userLimiterEnabled") : QStringLiteral("compressorEnabled"),
          limiter ? QStringLiteral("userLimiterNode") : QStringLiteral("compressorNode"));
}
}  // namespace

void WebAudioEffectsController::requestPlatformReduction(dalinira::engine::EngineView *view, bool limiter,
                                                        std::function<void(double, bool)> done) {
  if (!done) return;
  const Page *page = findPage(view);
  if (!enabled_ || !(limiter ? limiterEnabled() : compressorEnabled()) ||
      !page || !pageAlive(*page) || !page->object->property("dalinira-audio-graph-active").toBool()) {
    done(0.0, false);
    return;
  }
  const auto operation = limiter ? dalinira::engine::AudioOperation::LimiterMeter
                                 : dalinira::engine::AudioOperation::CompressorMeter;
  runInPage(*page, operation, {}, reductionMeterScript(limiter), [done = std::move(done)](const QVariant &value) {
    const QVariantMap result = value.toMap();
    const double reduction = result.value(QStringLiteral("reductionDb")).toDouble();
    const bool available = result.value(QStringLiteral("available")).toBool() && std::isfinite(reduction);
    done(available ? reduction : 0.0, available);
  });
}

void WebAudioEffectsController::requestCompressorGainReduction() {
  if (compressorMeterRequestPending_ || !panelVisible_ || !compressorEnabled()) return;
  prunePages();
  QVector<Page> liveViews;
  for (const Page &page : std::as_const(pages_)) {
    if (pageAlive(page) && page.object->property("dalinira-audio-graph-active").toBool()) liveViews.push_back(page);
  }
  if (liveViews.isEmpty()) {
    emit compressorGainReductionChanged(0.0, false);
    return;
  }

  compressorMeterRequestPending_ = true;
  const quint64 generation = ++compressorMeterRequestGeneration_;
  auto aggregate = QSharedPointer<CompressorMeterAggregation>::create();
  aggregate->remaining = liveViews.size();
  const QString script = reductionMeterScript(false);
  QTimer::singleShot(600, this, [this, generation] {
    if (generation == compressorMeterRequestGeneration_) compressorMeterRequestPending_ = false;
  });
  for (const Page &page : liveViews) {
    runInPage(page, dalinira::engine::AudioOperation::CompressorMeter, {}, script, [this, generation, aggregate](const QVariant &value) {
      if (generation != compressorMeterRequestGeneration_) return;
      const QVariantMap result = value.toMap();
      if (result.value(QStringLiteral("available")).toBool()) {
        const double reduction = result.value(QStringLiteral("reductionDb")).toDouble();
        if (std::isfinite(reduction)) {
          aggregate->available = true;
          aggregate->reductionDb = std::min(aggregate->reductionDb, reduction);
        }
      }
      if (--aggregate->remaining > 0) return;
      compressorMeterRequestPending_ = false;
      emit compressorGainReductionChanged(aggregate->available ? aggregate->reductionDb : 0.0, aggregate->available);
    });
  }
  if (aggregate->remaining == 0) {
    compressorMeterRequestPending_ = false;
    emit compressorGainReductionChanged(0.0, false);
  }
}

void WebAudioEffectsController::requestLimiterReduction() {
  if (limiterMeterRequestPending_ || !panelVisible_ || !limiterEnabled()) return;
  prunePages();
  QVector<Page> liveViews;
  for (const Page &page : std::as_const(pages_)) {
    if (pageAlive(page) && page.object->property("dalinira-audio-graph-active").toBool()) liveViews.push_back(page);
  }
  if (liveViews.isEmpty()) {
    emit limiterReductionChanged(0.0, false);
    return;
  }

  limiterMeterRequestPending_ = true;
  const quint64 generation = ++limiterMeterRequestGeneration_;
  auto aggregate = QSharedPointer<CompressorMeterAggregation>::create();
  aggregate->remaining = liveViews.size();
  const QString script = reductionMeterScript(true);
  QTimer::singleShot(600, this, [this, generation] {
    if (generation == limiterMeterRequestGeneration_) limiterMeterRequestPending_ = false;
  });
  for (const Page &page : liveViews) {
    runInPage(page, dalinira::engine::AudioOperation::LimiterMeter, {}, script, [this, generation, aggregate](const QVariant &value) {
      if (generation != limiterMeterRequestGeneration_) return;
      const QVariantMap result = value.toMap();
      if (result.value(QStringLiteral("available")).toBool()) {
        const double reduction = result.value(QStringLiteral("reductionDb")).toDouble();
        if (std::isfinite(reduction)) {
          aggregate->available = true;
          aggregate->reductionDb = std::min(aggregate->reductionDb, reduction);
        }
      }
      if (--aggregate->remaining > 0) return;
      limiterMeterRequestPending_ = false;
      emit limiterReductionChanged(aggregate->available ? aggregate->reductionDb : 0.0, aggregate->available);
    });
  }
  if (aggregate->remaining == 0) {
    limiterMeterRequestPending_ = false;
    emit limiterReductionChanged(0.0, false);
  }
}

void WebAudioEffectsController::applyToEngineView(dalinira::engine::EngineView *view) {
  if (const Page *page = findPage(view)) applyToPage(*page);
}

// Records whether a page reports a live DALI graph, from a script result.
static void markGraphState(const QPointer<QObject> &object, const QVariant &result) {
  if (!object) return;
  if (isAudioEligibleView(object, object->property("dalinira-audio-page-url").toUrl())) {
    const QVariantMap map = result.toMap();
    object->setProperty("dalinira-audio-graph-active",
                        map.value(QStringLiteral("ok")).toBool() && map.value(QStringLiteral("moduleLoaded")).toBool());
  } else {
    object->setProperty("dalinira-audio-graph-active", false);
  }
}

void WebAudioEffectsController::applyToPage(const Page &page) {
  if (!pageAlive(page)) return;
  QObject *object = page.object;
  const QUrl url = pageUrl(page);
  object->setProperty("dalinira-audio-page-url", url);
  if (!isAudioEligibleView(object, url)) {
    object->setProperty("dalinira-audio-graph-active", false);
    return;
  }
  // Effects off and never delivered to this document: nothing to bypass.
  if (!enabled_ && !object->property("dalinira-audio-graph-active").toBool()) return;
  if (qEnvironmentVariableIntValue("DALINIRA_FEATURE_DIAGNOSTICS") == 1) {
    qInfo().noquote() << "[AUDIO] effect parameter updated";
  }
  const QPointer<WebAudioEffectsController> guardedController(this);
  const QPointer<QObject> guardedView(object);
  runInPage(page, dalinira::engine::AudioOperation::Parameters, audioConfiguration(), parameterUpdateScript(), [guardedController, guardedView](const QVariant &result) {
    if (!guardedController) return;
    // Engines answer pending scripts with an invalid result when their page
    // is destroyed (e.g. closing a discarded tab), possibly from inside the
    // view's destructor, so the view must not be touched then.
    if (!result.isValid()) return;
    markGraphState(guardedView, result);
    guardedController->updateStatusFromResult(result);
    if (qEnvironmentVariableIsSet("DALINIRA_AUDIO_EFFECTS_TRACE")) {
      const QVariantMap map = result.toMap();
      QStringList contextStates;
      for (const QVariant &state : map.value(QStringLiteral("contextStates")).toList()) contextStates.push_back(state.toString());
      qInfo().noquote() << "[DaliNira DSP] apply result enabled=" << map.value(QStringLiteral("enabled")).toBool()
                        << "attached=" << map.value(QStringLiteral("mediaCount")).toInt()
                        << "module=" << map.value(QStringLiteral("moduleLoaded")).toBool()
                        << "contexts=" << contextStates.join(QLatin1Char(','))
                        << "error=" << map.value(QStringLiteral("error")).toString();
    }
    if (guardedView && result.toMap().value(QStringLiteral("needsBootstrap")).toBool()) {
      if (const Page *known = guardedController->findPage(guardedView)) guardedController->bootstrapPage(*known);
    }
  });
}

void WebAudioEffectsController::applyEqualizerBandToPage(const Page &page, int index) {
  if (index < 0 || index >= equalizerBands_.size()) return;
  if (!pageAlive(page) || !isAudioEligibleView(page.object, pageUrl(page))) return;
  if (!page.object->property("dalinira-audio-graph-active").toBool()) return;
  runInPage(page, dalinira::engine::AudioOperation::EqualizerBand,
    {{"index", index}, {"value", QString::number(equalizerBands_[index], 'f', 2).toDouble()}}, equalizerBandUpdateScript(index));
}

void WebAudioEffectsController::updateAudioPolicyForPage(const Page &page, const QUrl &url) {
  if (!pageAlive(page)) return;
  if (page.engine) page.engine->configureAudioBootstrap(audioConfiguration(true), authorizedLocalPlayer(page.object, url));
  page.object->setProperty("dalinira-audio-page-url", url);
  if (!isAudioEligibleView(page.object, url)) {
    bootstrapPages_.remove(page.object);
    page.object->setProperty("dalinira-audio-graph-active", false);
  }
}

void WebAudioEffectsController::bootstrapPage(const Page &page) {
  if (!pageAlive(page) || bootstrapPages_.contains(page.object)) return;
  if (!isAudioEligibleView(page.object, pageUrl(page))) return;
  // Output and EQ make the graph; the other modules are optional and a page
  // simply lacks the one that is unavailable.
  if (moduleSource(OutputModule).isEmpty() || moduleSource(EqModule).isEmpty()) {
    status_.engineAvailable = false;
    status_.enabled = enabled_;
    status_.detail = I18n::text(QStringLiteral("audio.status_module_missing"));
    status_.detailKey = QStringLiteral("audio.status_module_missing");
    status_.hardFailure = true;
    qWarning().noquote() << "[DaliNira DSP]" << status_.detail;
    emit statusChanged(status_);
    return;
  }
  const QObject *key = page.object;
  page.object->setProperty("dalinira-audio-page-url", pageUrl(page));
  bootstrapPages_.insert(key);
  ++diagnostics_.bootstrapsSent;
  const QPointer<WebAudioEffectsController> guardedController(this);
  const QPointer<QObject> guardedView(page.object);
  // The runtime is an async function (a Promise, which the page operation
  // does not return to the browser); its state is reported by the next
  // parameter update.
  const QString bootstrap = injectionScript(authorizedLocalPlayer(page.object, pageUrl(page))) + QStringLiteral(";\nundefined;");
  runInPage(page, dalinira::engine::AudioOperation::Bootstrap, audioConfiguration(true), bootstrap, [guardedController, guardedView, key](const QVariant &result) {
    if (!guardedController) return;
    guardedController->bootstrapPages_.remove(key);
    if (!result.isValid() || result.toMap().isEmpty()) return;  // destroyed page, or no report
    markGraphState(guardedView, result);
    guardedController->updateStatusFromResult(result);
  });
}

void WebAudioEffectsController::updateStatusFromResult(const QVariant &result) {
  const QVariantMap map = result.toMap();
  Status next;
  next.enabled = map.value(QStringLiteral("enabled"), enabled_).toBool();
  next.engineAvailable = map.value(QStringLiteral("moduleLoaded")).toBool() && map.value(QStringLiteral("ok")).toBool();
  next.attachedMediaCount = std::max(0, map.value(QStringLiteral("mediaCount")).toInt());
  for (const QVariant &rate : map.value(QStringLiteral("sampleRates")).toList()) {
    const int value = rate.toInt();
    if (value > 0 && !next.sampleRates.contains(value)) next.sampleRates.push_back(value);
  }
  const QString error = map.value(QStringLiteral("error")).toString();
  if (!error.isEmpty()) {
    next.detail = I18n::text(QStringLiteral("audio.status_error")).arg(error);
    next.detailKey = QStringLiteral("audio.status_error");
    next.detailArgs = {error};
    next.hardFailure = true;
    qWarning().noquote() << "[DaliNira DSP]" << next.detail;
  }
  else if (!enabled_) {
    next.detail = I18n::text(QStringLiteral("audio.status_bypassed"));
    next.detailKey = QStringLiteral("audio.status_bypassed");
  }
  else if (!next.engineAvailable) {
    next.detail = I18n::text(QStringLiteral("audio.status_graph_failed"));
    next.detailKey = QStringLiteral("audio.status_graph_failed");
    next.hardFailure = true;
  }
  else if (next.attachedMediaCount == 0) {
    next.detail = I18n::text(QStringLiteral("audio.status_no_media"));
    next.detailKey = QStringLiteral("audio.status_no_media");
  } else {
    next.detail = I18n::text(QStringLiteral("audio.status_attached")).arg(next.attachedMediaCount);
    next.detailKey = QStringLiteral("audio.status_attached");
    next.detailArgs = {QString::number(next.attachedMediaCount)};
  }
  const bool changed = status_.enabled != next.enabled || status_.engineAvailable != next.engineAvailable
      || status_.attachedMediaCount != next.attachedMediaCount || status_.sampleRates != next.sampleRates
      || status_.detail != next.detail;
  if (!changed) return;
  status_ = next;
  emit statusChanged(status_);
}
