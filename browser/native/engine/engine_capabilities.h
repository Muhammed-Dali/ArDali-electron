#pragma once

#include <QSet>

namespace dalinira::engine {

enum class EngineCapability {
  Navigation,
  JavaScript,
  History,
  Popups,
  PrivateProfile,
  Favicons,
  Downloads,
  AdultContentProtection,
  Permissions,
  AudioEffects,
  FindInPage,
  Zoom,
  Fullscreen,
  Print,
  DevTools,
  MediaRouting,
  // Page translation (needs the engine to run DaliNira's translation script).
  Translation,
  // "Save page as" writes the page itself (HTML), not a PDF of it.
  PageSave,
  // "Save as PDF" writes the rendered page to a PDF file.
  PrintToPdf,
  // Native vault password autofill through a feature-negotiated host actor.
  PasswordAutofill
};

class EngineCapabilities {
 public:
  bool supports(EngineCapability cap) const { return caps_.contains(cap); }
  void setSupported(EngineCapability cap, bool supported = true) {
    if (supported) {
      caps_.insert(cap);
    } else {
      caps_.remove(cap);
    }
  }

 private:
  QSet<EngineCapability> caps_;
};

} // namespace dalinira::engine
