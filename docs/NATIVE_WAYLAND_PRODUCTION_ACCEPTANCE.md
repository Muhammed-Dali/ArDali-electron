# Native Wayland production acceptance — implementation still incomplete

This is a test specification, not a PASS report or authorization to run.
No real run is permitted while health is STOP. The new descriptor tests are
not a GPU importer and are not connected to the product compositor. Native
Wayland must remain nondefault until every required real acceptance passes.

## Required run boundary

Use only the unchanged real health guard, fresh evidence, temporary browser
profiles and separately authorized real Gecko/KDE/GPU runs. Recovery needs
separate exact-plan approval. Keep the current i915 and editor SIGTRAP risks
open; this plan neither waives nor repairs them. Do not run a desktop probe
merely to populate this specification while the guard is stopped.

Every positive run must bind the actual runtime build, host PID/start time,
generation, native connection, window/tab/document epoch, configure serial,
buffer/commit identity and actual outer Qt presentation receipt. A software
renderer, screenshot alone, IPC feature string or frame callback cannot
establish hardware rendering or exact commit presentation.

## Test cases to implement and run after prerequisites

| ID | Procedure and required observation | Current status |
|---|---|---|
| GPU-01 | Verify native Wayland endpoints on both sides. Record Gecko WebRender hardware compositor, hardware render-node identity and actual GPU submission for changing content. Correlate it with imported buffers and the outer Qt submit/presentation receipt. Reject SWGL/llvmpipe/software fallback as hardware evidence. | NOT IMPLEMENTED / NOT RUN |
| GPU-02 | Exercise supported format/modifier negotiation. Reject unsupported modifiers/planes, invalid strides/offsets, oversized spans and external-only textures on a 2D sampling path. An invalid import must not publish content or open input. | Metadata admission tested independently; actual import NOT IMPLEMENTED |
| GPU-03 | Commit a buffer with an unsignaled acquire fence. It must not be sampled. Signal it, submit once, and bind the release fence to the last GPU sampling operation. Client destruction, late release, duplicate commits and context loss must not cause reuse or leak a lease. | NOT IMPLEMENTED / NOT RUN |
| GPU-04 | Resize grow/shrink and setGeometry repeatedly at DPR 1, 1.5 and 2. Capture every presented frame and input target. Require correct dimensions, no black/white edge, matching document seal and configure, no stale-document input. Include synchronized subsurfaces and live monitor-scale changes. | Real GPU NOT IMPLEMENTED / NOT RUN |
| GPU-05 | Navigate during queued GPU work, change document, close window and destroy/recreate context. Revoke old leases first. No old buffer/receipt/input may gain authority in the new epoch. Track descriptors, textures, images and fences back to baseline. | NOT IMPLEMENTED / NOT RUN |
| POP-01 | Open select/context/nested menus. Validate parent/client/document binding, configure acknowledgement, clipping and coordinate transforms; no surface may escape the page. Check popup keyboard/pointer grab, outside-click/Escape cancellation and parent focus restoration. | NOT IMPLEMENTED / NOT RUN |
| CLIP-01 | Copy and paste `İıŞşĞğÜüÖöÇç 😀` in both directions between the temporary Gecko page and a temporary KDE text editor. Record exact UTF-8 bytes/MIME type, user action and focused document lease. Revoke pending transfers on focus/document loss; reject background/foreign clients and over-budget payloads. No unbrokered client-to-client offers. | NOT IMPLEMENTED / NOT RUN |
| IME-01 | Use the actual session input method to compose Turkish text: inspect preedit, caret, selection, commit and cancellation. Test UTF-8 byte versus Qt UTF-16 offsets with supplementary characters, surrounding text and delete ranges. Change focus/tab/document mid-composition: cancel without committing into the new target. Keymap typing alone is not IME acceptance. | NOT IMPLEMENTED / NOT RUN |
| DND-01 | Drag synthetic text and a newly generated temporary file URI in both directions. Check allowed MIME/action negotiation, trusted pointer gesture, destination/document binding, drop exactly once, cancellation and revocation. Never use personal files. Reject oversized/late/foreign data and disallowed URL schemes. | NOT IMPLEMENTED / NOT RUN |
| WIN-01 | Open two Gecko windows with distinct documents, move focus and close one while frames, popup, clipboard and composition are pending. No surface, transfer, receipt or input may cross the window binding. | Full desktop path NOT IMPLEMENTED / NOT RUN |
| TAB-01 | Move a live tab between two windows repeatedly. Atomically revoke old input/transfer leases before detaching; bind the destination to a fresh native document/configure/frame receipt. Preserve history and content state. Confirm source cleanup and bounded resource counts after repeated transfer/cancel/close. | NOT IMPLEMENTED / NOT RUN |
| X11-C6 | Run the existing guarded C6 plan: 15 actual Gecko cases plus 4 motorless controls. Preserve X11 session selection and existing resize behavior. Any STOP ends execution. | Prepared separately; BLOCKED / NOT RUN |

## Existing native seal and the GPU gap

The preserved derived runtime contains `SetFrameSealLocked()` and
`dng_frame_seal_manager_v1_seal()` in WaylandSurface. The currently located
caller is `WindowSurfaceWaylandMultiBuffer::Commit`, the software buffer path.
`RenderCompositorEGL::EndFrame` uses `SwapBuffers`; this is not proof that
the custom seal identifies the exact buffer Mesa attaches for that swap.
A GPU adapter must establish that mapping from native producer observations,
without deriving authority from an actor message or size agreement. No ESR
source was patched by the descriptor admission work.

Likewise descriptor validation and FD duplication do not certify that a file
is a dma-buf, that GPU work completed, or that Qt presented it. The native
importer, real acquire/release fence transport, exact Qt submit adapter and
desktop protocol brokers remain implementation work. Do not advertise a
dmabuf global or change launch mode based on the independent test result.
