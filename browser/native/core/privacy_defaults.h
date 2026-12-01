#pragma once

#include <QSettings>
#include <QString>
#include <QStringList>

// The privacy settings that more than one reader resolves from
// browser-preferences.ini: the profile service (Settings) and the Gecko host's
// preference projection and font decision. Both read through these helpers so
// a default can never differ between them. A default applies only while the
// key was never stored; an explicit stored value always wins.
namespace dalinira::privacy {

inline QString etpModeKey() { return QStringLiteral("privacy/etpMode"); }
inline QString resistFingerprintingKey() { return QStringLiteral("privacy/resistFingerprinting"); }
// The bundled standard font set under strict resist fingerprinting (Katı).
inline QString standardFontsKatiKey() { return QStringLiteral("privacy/standardFontsKati"); }
// The Phase-3 key: before the Sıkı switch existed it was the only font switch
// and applied under Katı alone. A stored value is the user's explicit Katı
// choice; it is read while the Katı key is absent and never rewritten (only
// the user's explicit "Restore defaults" removes it with the Katı key).
inline QString legacyStandardFontsKey() { return QStringLiteral("privacy/standardFonts"); }
// The bundled standard font set under Strict Enhanced Tracking Protection (Sıkı)
// while strict resist fingerprinting is off.
inline QString standardFontsSikiKey() { return QStringLiteral("privacy/standardFontsSiki"); }

// Custom Enhanced Tracking Protection controls.
inline QString etpCustomTrackersKey() { return QStringLiteral("privacy/etpCustomTrackers"); }
inline QString etpCustomCryptominersKey() { return QStringLiteral("privacy/etpCustomCryptominers"); }
inline QString etpCustomKnownFingerprintersKey() { return QStringLiteral("privacy/etpCustomKnownFingerprinters"); }
inline QString etpCustomSuspectedFingerprintersKey() { return QStringLiteral("privacy/etpCustomSuspectedFingerprinters"); }
inline QString stripTrackingParametersKey() { return QStringLiteral("privacy/stripTrackingParameters"); }
inline QString globalPrivacyControlKey() { return QStringLiteral("privacy/globalPrivacyControl"); }
inline QString httpsOnlyModeKey() { return QStringLiteral("privacy/httpsOnlyMode"); }
inline QString adultContentProtectionKey() { return QStringLiteral("privacy/adultContentProtection"); }
inline QString cookiePolicyKey() { return QStringLiteral("content/cookiePolicy"); }
inline QString insecureContentPolicyKey() { return QStringLiteral("content/insecureContentPolicy"); }
inline QString siteDataPolicyKey() { return QStringLiteral("content/siteDataPolicy"); }
inline QString secureDnsModeKey() { return QStringLiteral("security/secureDnsMode"); }
// The DNS-over-HTTPS resolver address (a preset or one the user typed).
inline QString secureDnsTemplateKey() { return QStringLiteral("security/secureDnsTemplate"); }

// Enhanced Tracking Protection: "standard", "strict" or "custom".
inline QString defaultEtpMode() { return QStringLiteral("strict"); }
inline constexpr bool kDefaultResistFingerprinting = false;
inline constexpr bool kDefaultStandardFontsKati = true;
inline constexpr bool kDefaultStandardFontsSiki = false;
// Custom ETP scopes: "all", "pbm_only" or "off".
inline QString defaultEtpCustomTrackers() { return QStringLiteral("pbm_only"); }
inline constexpr bool kDefaultEtpCustomCryptominers = true;
inline constexpr bool kDefaultEtpCustomKnownFingerprinters = true;
inline QString defaultEtpCustomSuspectedFingerprinters() { return QStringLiteral("pbm_only"); }
inline constexpr bool kDefaultStripTrackingParameters = true;
inline constexpr bool kDefaultGlobalPrivacyControl = true;
// Gecko HTTPS-Only mode: "off", "pbm_only" or "all".
inline QString defaultHttpsOnlyMode() { return QStringLiteral("off"); }
inline constexpr bool kDefaultAdultContentProtection = true;
// "partition_foreign", "third_party", "reject_trackers", "block_all" or "allow_all".
inline QString defaultCookiePolicy() { return QStringLiteral("third_party"); }
// "block" or "allow" (active mixed content).
inline QString defaultInsecureContentPolicy() { return QStringLiteral("block"); }
// "allow", "delete_on_exit" or "block".
inline QString defaultSiteDataPolicy() { return QStringLiteral("allow"); }
// "system", "fallback" or "secure".
inline QString defaultSecureDnsMode() { return QStringLiteral("system"); }
inline QString defaultSecureDnsTemplate() { return QStringLiteral("https://cloudflare-dns.com/dns-query"); }

// site-protection.ini (SiteProtectionSettings): the page's global protection
// switches. Their absent value falls back to a migrated legacy blocker file,
// so a reset stores these explicitly instead of removing the keys.
inline constexpr bool kDefaultSiteProtectionEnabled = true;
inline constexpr bool kDefaultSiteProtectionAutoReload = true;
inline constexpr bool kDefaultHttpsByDefault = true;
inline constexpr bool kDefaultFingerprintProtection = true;
inline constexpr bool kDefaultHideCookieNotices = true;

// The browser-preferences.ini keys the Privacy & Security page's "Restore
// defaults" removes: each of them is a privacy/security configuration
// whose default is "never stored". User data and per-site data
// (customPermissions/*, history, bookmarks, the DoH resolver address, proxy
// settings, passwords) are never part of it.
inline QStringList resettablePreferenceKeys() {
  return {etpModeKey(), etpCustomTrackersKey(), etpCustomCryptominersKey(), etpCustomKnownFingerprintersKey(),
          etpCustomSuspectedFingerprintersKey(), stripTrackingParametersKey(), globalPrivacyControlKey(),
          httpsOnlyModeKey(), resistFingerprintingKey(), standardFontsKatiKey(), legacyStandardFontsKey(),
          standardFontsSikiKey(), adultContentProtectionKey(), cookiePolicyKey(), insecureContentPolicyKey(),
          siteDataPolicyKey(), secureDnsModeKey()};
}

inline bool isEtpMode(const QString &mode) {
  return mode == QLatin1String("standard") || mode == QLatin1String("strict") || mode == QLatin1String("custom");
}
// An unknown stored value is no choice: the default applies.
inline QString normalizedEtpMode(const QString &value) {
  const QString mode = value.trimmed().toLower();
  return isEtpMode(mode) ? mode : defaultEtpMode();
}

inline QString etpModeFrom(const QSettings &prefs) {
  return normalizedEtpMode(prefs.value(etpModeKey(), defaultEtpMode()).toString());
}
inline bool resistFingerprintingFrom(const QSettings &prefs) {
  return prefs.value(resistFingerprintingKey(), kDefaultResistFingerprinting).toBool();
}
inline bool standardFontsKatiFrom(const QSettings &prefs) {
  if (prefs.contains(standardFontsKatiKey())) return prefs.value(standardFontsKatiKey()).toBool();
  if (prefs.contains(legacyStandardFontsKey())) return prefs.value(legacyStandardFontsKey()).toBool();
  return kDefaultStandardFontsKati;
}
inline bool standardFontsSikiFrom(const QSettings &prefs) {
  return prefs.value(standardFontsSikiKey(), kDefaultStandardFontsSiki).toBool();
}

// Which switch governs the standard font set: Katı (strict resist
// fingerprinting on, whatever the ETP mode), Sıkı (Katı off, ETP strict) or
// none (Katı off, ETP standard or custom: font protection is not applied).
enum class StandardFontsMode { Kati, Siki, Unsupported };

struct StandardFontsInputs {
  bool resistFingerprinting = kDefaultResistFingerprinting;
  QString etpMode = defaultEtpMode();
  bool katiFonts = kDefaultStandardFontsKati;
  bool sikiFonts = kDefaultStandardFontsSiki;
};

inline StandardFontsMode standardFontsMode(bool resistFingerprinting, const QString &etpMode) {
  if (resistFingerprinting) return StandardFontsMode::Kati;
  if (normalizedEtpMode(etpMode) == QLatin1String("strict")) return StandardFontsMode::Siki;
  return StandardFontsMode::Unsupported;
}
inline StandardFontsMode standardFontsMode(const StandardFontsInputs &in) {
  return standardFontsMode(in.resistFingerprinting, in.etpMode);
}
// The governing switch is on (the bundle's validity is decided by the host).
inline bool standardFontsWanted(const StandardFontsInputs &in) {
  switch (standardFontsMode(in)) {
    case StandardFontsMode::Kati: return in.katiFonts;
    case StandardFontsMode::Siki: return in.sikiFonts;
    case StandardFontsMode::Unsupported: return false;
  }
  return false;
}

inline StandardFontsInputs standardFontsInputsFrom(const QSettings &prefs) {
  StandardFontsInputs in;
  in.resistFingerprinting = resistFingerprintingFrom(prefs);
  in.etpMode = etpModeFrom(prefs);
  in.katiFonts = standardFontsKatiFrom(prefs);
  in.sikiFonts = standardFontsSikiFrom(prefs);
  return in;
}

}  // namespace dalinira::privacy
