#pragma once
#include "gecko_host_process.h"

namespace dalinira::engine {
class GeckoSession;
class GeckoPresentationBackend;

// Explicit native-code injection, never selected by an environment variable.
// A transport must be prepared before launch and admit the exact host before
// returning to the event loop. IPC authentication remains independent.
class GeckoNativeDisplayTransport {
 public:
  virtual ~GeckoNativeDisplayTransport() = default;
  virtual bool platformUsable(QString *why) const = 0;
  // False acquires no ownership and cleans up only this attempt's resources.
  virtual bool prepareLaunch(GeckoHostProcess::Config &launch, quint64 generation, QString *why) = 0;
  virtual bool hostStarted(qint64 pid, quint64 generation, QString *why) = 0;
  virtual void stop() = 0;
  virtual GeckoPresentationBackend *createPresentation(GeckoSession *session, QObject *owner) = 0;
};
}
