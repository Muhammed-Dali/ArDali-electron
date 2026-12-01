# Native Wayland prototype (Stage 2a/2b, engine-free)

A private nested Wayland compositor (QtWaylandCompositor 6.12) inside the
browser process. The Gecko host (stock GTK3 Wayland backend) connects only to
it; its `DNG-HOST <tag>` toplevel is presented in a `QWindow` page window.
DaliNira brokers input, focus and scale.

This directory is standalone. The root product build does not include it, and
no product setting, environment variable or display plan selects it. X11
remains the product path. Synthetic and GTK3 results here do **not** establish
native Wayland Gecko support. Only the sealed real-engine run (see "Next
real-engine attempt") can do that.

## Build and test (no installs, no desktop, no real Gecko)

```sh
nice -n 19 ionice -c3 cmake -S browser/native/engine/gecko/wayland -B build/wayland-claude -G Ninja
nice -n 19 ionice -c3 cmake --build build/wayland-claude --parallel 2
DNG_WL_ROOT_BASE=build/wayland-claude nice -n 19 ionice -c3 \
  browser/native/engine/gecko/wayland/tests/run-isolated.sh build/wayland-claude          # DPR 1 2 1.5
DNG_WL_SUITE=host DNG_WL_ROOT_BASE=build/wayland-claude nice -n 19 ionice -c3 \
  browser/native/engine/gecko/wayland/tests/run-isolated.sh build/wayland-claude
```

The runner runs with an offscreen Qt and an empty environment, under
Landlock. Each run gets a private root (placed in the build dir by
`DNG_WL_ROOT_BASE`) and runs with `ulimit -c 0`. Clients are the Qt raster
client, the raw libwayland client and the GTK3 client (`tests/wayland_gtk_client.c`).

## What GTK3 needs that the Qt client did not (2026-11-15)

| Need | Finding | Compositor answer |
|---|---|---|
| Data-device manager | GDK defers seat setup until one exists. Every copy or drag creates a `wl_data_source`. | Brokered clipboard (`ClipboardBroker`, `Options::brokerClipboard`, default on; off = the former inert v1 endpoint). Only the admitted client that has the seat keyboard may publish a selection: its allow-listed types (UTF-8 text, `text/html`, `image/png`) are read through non-blocking pipes (16 MiB, 3 s) and written to the desktop clipboard. Any other client's selection is kept (cancelled when replaced) but never read. Only the focused client is offered the desktop clipboard; its offers die when it loses the keyboard (receive closes the fd). `start_drag` cancels its source (drag and drop is not brokered yet). Sources and devices stay bounded (16 and 8 per client). |
| Decorations | GTK3 and Gecko (`nsWindow` `ShouldUseCSD`, `gdk_wayland_display_prefers_ssd`) read `org_kde_kwin_server_decoration_manager`, not xdg-decoration. `maximized` removes the shadow but not the title bar. `GTK_CSD=0` changes nothing on Wayland (test row). | The manager is advertised in Server mode. No decoration pixel is presented (edge-pixel assertions). Each client may hold at most 64 decoration objects. |
| Second seat binding | Gecko binds its **own** `wl_seat` plus `wl_keyboard`/`wl_pointer` (`widget/gtk/nsWaylandDisplay.cpp`). `QWaylandKeyboard` serves exactly one keyboard per client, the most recently bound (`QWaylandKeyboardPrivate::focusResource`). | DaliNira owns the `wl_seat`/`wl_keyboard` (`gecko_wayland_keyboard.{h,cpp}`); see "Keyboard". |
| Mapping before the title | A GtkWindow shown before its title binds it maps at its own default size (1280x800). This is the X11 "144 ms" bug class. | Nothing is presented, and no input is routed, until the client acks a page configure. Content that predates the binding is shown only from the first commit with the page size (`GeckoWaylandPageWindow` invariant 6). |
| Cursor | `wl_pointer.set_cursor` is sent on enter. | Qt's pointer accepts it. The cursor surface is never composited (test). |
| Scale | GTK3 uses integer buffer scale only (`ceil(DPR)`). | DPR 1 and 2 are 1:1. At DPR 1.5 the 2x buffer is downsampled by the page, with no stray pixels away from content edges (test). |

Observed and not changed: GDK 3.24.52 emitted no `motion-notify` for motion
that arrived in the same dispatch as `wl_pointer.enter` plus its `set_cursor`.
The test pauses between the two.

## Keyboard (decision)

**Decision: DaliNira owns `wl_seat` and `wl_keyboard`.** The keyboard path uses
no `QWaylandKeyboard`, no `Qt6::GuiPrivate`, no QPA key injection and no
application-wide event filter. Qt's `QWaylandPointer` is kept and receives
`get_pointer` through public `addClient()`.

- **Correctness.** Every `wl_keyboard` of the focused client gets
  enter/leave/key/modifiers, as with wlroots, KWin and Mutter. This was the
  root cause of both real-run keyboard failures (below).
- **Keymap, from the session.** When Qt runs as a Wayland client
  (`gecko_wayland_session_keyboard.{h,cpp}`), DaliNira binds its own
  `wl_keyboard` on the session seat (public
  `QNativeInterface::QWaylandApplication::seat()`). It takes the session's
  keymap, every later change of it, and the repeat rate/delay. Each change is
  re-sent to all bound clients, and the focused client gets leave/enter around
  it. Otherwise (X11, offscreen) the configured RMLVO in `Options::keymap`
  applies, else xkbcommon's `XKB_DEFAULT_LAYOUT/VARIANT/OPTIONS`, else `us`.
  The browser setting or environment that feeds `Options::keymap` is an
  integration item outside this directory.
- **Tested layouts.** `us`, `de` (`z`, `dead_acute`) and `tr`: ı ş ğ i ö ç ü,
  and Shift+i = İ. A runtime change from `us` to `tr` is picked up. In the
  nested run (a Qt Wayland client inside a private "session" compositor
  configured `tr`) the inner compositor reports the session layout "Turkish".
- **Keyboard state at focus-in.** No stale key survives a focus change: each
  visit starts from a state rebuilt from the real keyboard. A keymap change
  re-enters with the CURRENT state (the session's, else the visit's own xkb
  state), so a Ctrl released since the enter stays released and a Caps Lock
  toggled during the visit stays on. Without a session keyboard, the held-key
  picture belongs to the browser window and is shared by all its pages
  (Ctrl+Tab from page A, release in B, click into A: nothing held).
  - From the session keyboard while the browser window has the session focus:
    held keys (only modifier keys are reported), latches, locks and the layout
    group.
  - Otherwise from the browser window's own key events (`KeyboardHint`): keys
    held by native scan code, and the lock state of the last event
    (`QKeyEvent::nativeModifiers`, X11 style). Held keys are cleared when the
    keyboard focus leaves the browser window, the only way a release can be
    missed.
  - A key held at enter gets its release forwarded. A keyboard bound late gets
    the same held keys.
  - Tests: Ctrl held across focus-in (Ctrl+C is Ctrl+C), Caps and Num Lock on
    at focus-in, release while unfocused, and a release lost to another
    application.
- **Security.** No hook sees keys outside the browser window. The session
  compositor sends key events only while a DaliNira window has its focus.
  Filters exist only on the page's own top-level window (lock state) and in
  the adapter (per-widget).
- **Open.**
  - The X11 fallback's lock state comes from the last key event; there is no
    query API.
  - IME is Stage 3.

## Presentation gate (invariant 6) and lost acks

Before the client acks a page configure, nothing is presented, no input is
routed and **no keyboard focus is given**. A `focusEmbedded()` made earlier
returns false and stays pending. It completes when the gate opens, unless the
intent changed meanwhile (`focusQt`, hide, another page taking the keyboard),
the same semantics as the X11 pending page focus. Any move of Qt's focus
after the request (the address field, another window) drops it. At
completion the intent is checked again: Qt's focus is unchanged and, with the
adapter, its rules hold (Qt focus on the container, owner active, no
popup/modal). A new configure (e.g. each step of a resize) restarts the
lost-ack commit count. Keys typed while the gate is
closed are never delivered and never replayed. A click focuses the page only
when it hits presented content.

The adapter emits `embeddedViewable` only when the gate opens. If the gate does
not open, the page emits `presentationFailed` (gate `"failed"`) and the adapter
maps it to the seam's recoverable `embeddedGeometryRefused`. A dedicated signal
is proposed in `STAGE2-OUTSIDE.patch`. The failure is raised:
- without a timer, after 120 root commits with no ack;
- otherwise, after a bounded wait (`setAckTimeout`, default 10 s) that starts
  only while the page is presented.

When the page is shown again it re-sends its configure (the retry). A client
that is gone loses its surface, as before.

## Caps

Every cap is per client. Wayland has no non-fatal refusal for a request that
creates an object, so each cap below disconnects that client: this is fatal by
design. A well-behaved toolkit stays far below every cap.

| Object | Cap |
|---|---|
| `wl_seat` binds | 8 |
| `wl_keyboard` | 8 |
| `wl_touch` | 4 |
| Data-device manager binds | 4 |
| Data devices | 8 |
| Data sources | 16 |
| KDE decoration manager binds | 4 |
| KDE decorations | 64 live and 256 including inert ones |

A decoration is tied to its surface: when the surface is destroyed the
decoration becomes inert and no longer counts as live. A second decoration for
the same surface is inert. A client that creates and destroys surfaces never
reaches the live cap (test `kde-churn-100`).

The surface, toplevel, buffer and copy-budget caps are unchanged.

## Damage-driven copies (Stage 2 prerequisite)

Copies are taken at commit time, inside `wl_shm_buffer_begin_access`/
`end_access`, of the committed damage only, into a persistent owned snapshot.
A first buffer or a size/format change initialises a full snapshot. The copy
budget per client is unchanged.

Measured (`damageCopyBytesAtLargeSizes`, all three DPRs):

| Buffer | Old cost (full copy per commit) | Animated 64x64 region |
|---|---|---|
| 1920x1080 | 8,294,400 B per commit | 16,384 B per frame |
| 3840x2160 | 33,177,600 B per commit | 16,384 B per frame |

**Off-thread copying is not implemented, by design.** When an access faults,
`wl_shm_buffer_end_access()` posts the protocol error itself, and libwayland's
server API is not thread-safe. A worker thread would therefore race the
dispatch loop exactly in the failure case the bracket exists for. Full-frame
updates (video, scrolling) still cost one full copy plus the CPU composition.
That cost belongs to the dmabuf/GL zero-copy path, which removes the copy
altogether.

## Real-run root causes (evidence in build/phase2b-evidence, read-only)

1. **Title bar inside the page (dpr1, 02:06).**
   - Cause: no `org_kde_kwin_server_decoration_manager` at that time, so GTK3
     and Gecko chose CSD. The window geometry `0,0 400x300` was correct and
     included the bar.
   - Reproduced engine-free (row `no-server-decoration`). The manager removes
     it.
   - Not yet seen with real Gecko: the 03:38 run failed before any screenshot.
2. **Keyboard and `hostWindowActive` (both runs).**
   - Cause: Qt sent enter/key only to the Gecko host's private `wl_keyboard`.
     GDK's keyboard never got enter, so there was no GtkWindow focus-in, no
     Gecko window activation, no `activate`/`focus` IPC event, and keys went to
     `nsWaylandDisplay`'s listener, which ignores them.
   - Reproduced engine-free (`gtkWithGeckoSeatGetsKeysPointerAndActivation`).
     It failed with `QWaylandKeyboard` and passes with the seat keyboard.
   - Assumption: Gecko binds its keyboard after GDK's. GDK binds during
     display open, `nsWaylandDisplay` afterwards, and the stand-in shows the
     same order.

## Containment (needed before any product use)

`STAGE2-OUTSIDE.patch` (not applied) gives the host a private
`<run>/runtime` `XDG_RUNTIME_DIR`. That is neither the session's directory nor
the endpoint directory, where libraries would otherwise create files and
sockets. It also drops `GTK_CSD` and `MOZ_GTK_TITLEBAR_DECORATION`, which were
shown to be ineffective.

Still inherited, by design or by decision:
- `DBUS_SESSION_BUS_ADDRESS` (portals, notifications; AT-SPI also finds
  `org.a11y.Bus` through it);
- the input method variables;
- `PULSE_SERVER`. Without it, audio is lost once `XDG_RUNTIME_DIR` is private.

A product launch needs:
- a mount namespace that hides `/run/user/<uid>` and `/tmp/.X11-unix` (tmpfs)
  and binds in only the private socket;
- either a network namespace (not possible with networking) or Landlock
  abstract-socket scoping (`LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET`, ABI 6) for
  the abstract X11 socket;
- **the PID-namespace admission fix.** If only the host is put in its own PID
  namespace, the launcher sees bwrap's PID and host-only admission refuses
  the real host. Register the real host PID (the bwrap child) or use the
  explicit descendant opt-in. Inside one namespace (the sealed probe),
  `SO_PEERCRED`, the pidfd and the launched PID agree.

## Next real-engine attempt (not run; needs a fresh operator authorisation)

**Prerequisites**
- This round's sources, built in `build/wayland-claude`.
- Green at DPR 1, 2 and 1.5: the compositor suite, the host suite, and the
  sealed supervisor in synthetic mode.
- No guard STOP active.
- A fresh evidence directory under `build/`.
- For this operator (Turkish Q): the probe's outer private compositor plays the
  desktop session with a `tr` keymap. The inner compositor must report the
  session layout "Turkish" before any key is sent (probe REQUIRE).

**Command**
```sh
env DALINIRA_GECKO_HOST_TESTS=1 DALINIRA_REAL_WAYLAND_ACCEPTANCE=1 nice -n19 ionice -c3 python3 -I \
  browser/native/engine/gecko/wayland/tests/real_probe_sealed.py build/wayland-claude/dng_wayland_real_probe \
  scratch/gecko-esr-20261110/build-a/runtime build/gecko-host build/test-logs/wayland-prototype/real-wayland-dpr1-v3 1
```

**Pass criteria** (all in `result.json`, exit 0)
1. `passed:true`.
2. Frame composition, recorded per frame at composition time:
   - `firstPageSize == "400x300"`;
   - `fixtureFrames >= 1`;
   - `misSizedFramesBeforeResize == 0`;
   - `frameViolations == []`.

   Every content frame before the resize was composed from a commit whose
   window geometry and root size equal the first content frame's page size.
   Every fixture frame shows the quadrant colours on rows y=1 and y=h-2,
   columns x=1 and x=w-2, and all four corners. Together these mean no title
   bar, no CSD shadow and no wrong-size first frame.
3. The keymap layout is "Turkish", taken from the session keyboard. The host
   reports window activation (`focus active:true`).
4. Keys are injected as evdev codes at the OUTER (session) compositor and
   travel the full path: inner Qt Wayland client with native scan codes →
   adapter → page `forwardKey` (key filter, gate) → seat keyboard → host.
   - KEY_A turns the first quadrant cyan.
   - KEY_B, consumed by the adapter's key filter, never reaches content
     (`keysConsumed` increases, the quadrant stays cyan).
   - KEY_APOSTROPHE (40) and KEY_I (23) give "i" and "ı" on Turkish Q
     (`turkishKeys` = `#808080`, `#800080`). The input holds "aiı"
     (second quadrant `#008080`). Under US they would give "'" and "i".
5. Ctrl+A then Ctrl+C, through the same path:
   - `inertSelections` increases;
   - `clientsGone` does not change;
   - the session stays Ready;
   - the next click still turns the second quadrant magenta.
6. Qt address-field focus returns.
7. After the resize to 640x420:
   - `resizedFrames >= 1`;
   - EVERY output frame is edge-exact, including `transitionalFrames`;
   - at least one genuinely resized scene follows the temporary scaled
     content (`dngSized=1`, `dngResizeScaled=0`); scaling is not proof of a
     newly rendered client buffer;
   - no mis-sized frame follows that resized scene;
   - geometry is `0,0 640x420`.
8. Cleanup is `graceful`, with no leftovers and the socket removed.

DPR 2 and 1.5 are separate, later runs.

### Asynchronous document resize presentation

Current real-engine status: DPR1 acceptance still FAILS. The final captured
bad frame used full 640×420 copies for both layers, with matching source and
destination geometry, but carried the old-sized client painting. Size/ack
alone is not a content-paint readiness fence. Native Wayland remains disabled
in normal product selection; see the report below for the remaining blocker.

The Gecko adapter explicitly opts its document page into
`setResizeContentToViewport(true)`. A layer observed covering the viewport
continues to cover it while GTK's root and the document subsurface commit
their new buffer sizes independently. Its existing compositor-owned pixels
are temporarily scaled; descendant placement and pointer/grab coordinates
use the same transform. No client bytes are accessed during rendering, no
extra buffer copy is introduced, and small independent overlays retain their
geometry once the root catches up. Destroy/unmap removes that layer as before.
Generic prototype pages keep their declared surface geometry unless opted in.

Per-frame `dngResizeScaled` and `dngSized` distinguish this temporary
presentation from actual resized client content. Damage copying, configure/
input gates, keyboard routing and callback delivery retain their existing
paths. The new regression reproduces black then white edges without the
policy, checks every resize output with it, and checks pointer mapping during
growth/shrink at DPR 1, 2 and 1.5. See
`docs/research/gecko/NATIVE-WAYLAND-RESIZE-20261115.md` for evidence and the
separately authorized real-engine result (or its pending status).

Viewport source/destination changes also invalidate the damage-copy baseline:
damage outside a previous crop may not have reached `QWaylandView`'s visible
damage. The next mapping commit therefore refreshes the owned snapshot; stable
mapping commits still copy only damage. The source-expansion regression fails
without this refresh and passes with it.

`dngLayers` records buffer/source/draw rectangles plus `lastCopyFull` and
`lastCopiedBounds` from the actual copy operation. `snapshotDifferences` is
null unless the separate test-hook SHM audit actually ran; ordinary product
builds contain no reference-audit read path. The diagnostic-only audit target
is excluded from normal builds and requires an additional explicit gate.

## Still open

- Real Gecko acceptance.
- Stage 3: popups, text-input/IME, brokered clipboard and drag-and-drop.
- Session-keymap acceptance on the real desktop session (tested nested and sealed only).
- GPU/dmabuf presentation.
- Mixed-monitor scale changes.
- Full tab transfer with real Gecko.
- Desktop-compositor acceptance.
