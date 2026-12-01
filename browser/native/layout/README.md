# Browser layout responsibilities

`BrowserWindow` owns the browser's tabs and actions. It publishes tab/page
snapshots to the panel; it does not implement panel rendering, backdrop parsing,
or navigation-widget placement.

| Component | Responsibility |
| --- | --- |
| `BrowserSidePanel` | Panel widgets, row rendering, appearance, and user-intent signals. |
| `BrowserSidePanelController` | Project tab snapshots, loading icons, active-page layout input, layout preferences, and asynchronous New Tab backdrop updates. |
| `BrowserLayoutController` | Docking, left/right placement, auto-hide state, reveal, and animation. |
| `NavigationControlsController` | Move the existing navigation widgets between toolbar and panel while preserving their state, connections, and focus. |
| `BookmarkBarController` | Bookmark bar docking and reveal. |
| `SidePanelQuickAccessWidget` | Stable saved-site rows, active selection, and unpin intent; no page creation. |

Panel controllers do not include or depend on `BrowserWindow`. Tab selection,
creation, closure, and cross-window transfer remain browser actions; the panel
emits intent rather than maintaining a second tab model. Tab models, strip,
groups, and drag machinery live in `desktop_tabs/`.

Saved quick-access records are shared by both layouts: the classic toolbar
shows the shortcuts, while a sidebar shows them as fixed site rows and hides
the top bookmark bar. `browser_window_quick_access.cpp` resolves a row to one
live tab (or lazily opens it), adopts an already-open matching document, and
keeps its original shortcut identity across navigation and session restore.
The live tab remains in the normal tab model; only its duplicate sidebar row
is hidden, preserving real indices for drag/hover/close actions. Unpinning
returns that document to Open Tabs without closing it.

Engine/native surface visibility belongs to `engine/gecko/`, not the panel.
Keep its deferred first-presentation synchronization intact when changing panel
layout: New Tab must appear on the first selection, including after auto-hide.

Backdrop replies are guarded by the published page revision and controller
lifetime. A delayed reply cannot recolor a different tab, a loading document,
or a classic layout.

Regression checks: `browser-sidebar-quick-access`, `browser-side-panel-controller`, `browser-sidebar-chrome`,
`browser-sidebar-native-surface`, and the opt-in real-Gecko
`browser-gecko-first-presentation-sealed` test (private software display, no
desktop or GPU-device access).
