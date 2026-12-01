#pragma once

#include <QMetaType>

namespace dalinira {

// The one tab lifecycle model shared by both engines and by the browser's
// memory saver (TabPerformanceManager). Engines map it onto their own
// mechanisms:
//   Active     full speed.
//   Frozen     background: Gecko suspends the page's windows (timers and
//              events) and stops rendering it.
//   Discarded  "sleeping": the content process resources are released
//              and only URL, title, favicon and session history are kept. The
//              page is restored (reloaded from its history entry) on waking.
enum class TabLifecycleState { Active, Frozen, Discarded };

} // namespace dalinira

Q_DECLARE_METATYPE(dalinira::TabLifecycleState)
