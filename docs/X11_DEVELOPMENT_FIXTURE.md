# Independent motorless X11 development tests

This is development evidence only. It neither calls nor replaces the real
health guard. It cannot activate a successor, write an approval, reset a
cursor or satisfy Gecko/Wayland/GPU production acceptance.

Run the boundary tests first, then the paired motorless regression:

```sh
PYTHONDONTWRITEBYTECODE=1 nice -n 19 ionice -c3 \
  python3 -I scripts/test_x11_development_fixture.py --with-resize
```

The fixture is not launched if a boundary test fails. Bubblewrap and Xvfb
must already be available; sandbox/namespace refusal is FAIL, with no
fallback. The outer execution environment must permit bubblewrap to create
its private namespaces. No real guard approval is consumed by this command.

For a single fixed fixture run, choose a fresh simple name:

```sh
PYTHONDONTWRITEBYTECODE=1 nice -n 19 ionice -c3 \
  python3 -I scripts/x11-development-fixture.py my-fresh-run
```

## Isolation and local failure semantics

The child gets a new mount, PID, network, user and session namespace with
capabilities dropped. Only system libraries/configuration and the two fixed
test executables are mounted read-only. System Firefox is masked; the
checkout, development Gecko runtime, personal home, host /proc, /sys,
GPU devices, desktop sockets and host network are absent. Xvfb and the
reparenting test WM run inside this namespace using software rendering.
The only writable host bind is the fresh run directory under
`build/x11-development/`. The command, binary paths and arguments are fixed;
there is no arbitrary-command, runtime, desktop, guard-state or evidence-path
option. The internal Gecko opt-in exists only to dispatch the existing
Gecko-free fixture branch; no Gecko host is launched.

Core dumps are disabled. The runner bounds command time and kills its process
group on timeout. Missing sandbox support, a nonzero exit, timeout or changed
protected-state fingerprint yields a local FAIL with `stopped: true`.
An existing run directory is never reused. A new development attempt uses
a new directory and preserves prior failures; this never recovers a real
health STOP. An unrelated real system failure remains subject to the normal
guard policy; these tests cannot establish that the i915 platform is healthy.

Each result has schema `dalinira-development-only-v1` and
`acceptanceEligible: false`, even on PASS. It records artifact hashes and
checks the bytes and metadata of the real guard/recovery files before and
after each run. Boundary tests exercise real namespace isolation, injected
exit 77, timeout, sandbox unavailability, output reuse/path traversal refusal
and rejection of development results by the unchanged recovery validator.
This boundary applies to sandboxed test descendants; the host operator still
controls the checkout and is not an adversary contained by this runner.

## Resize regression

The former completion predicate accepted agreement between Qt and server
at their previous size immediately after an asynchronous WM resize request.
That is not acknowledgement of the requested resize. The fixture now waits
for the requested Qt size as well as server/container agreement. Measurement
queries use the separate observer connection. The 8-second bound and
4-pixel event-by-event geometry criterion are unchanged.

`legacy-completion-control` pauses only the private test WM before sending
the resize, selects the old completion predicate, captures the completion
size and resumes the WM. With the same strict requested-size postcondition,
its premature success is a deterministic local FAIL. The fixed path must pass grow, shrink and setGeometry with zero
violations. Both plain QWidget resize directions must still reproduce the
host-before-parent bug. No production geometry helper or guard policy was
changed by this fix.

Real Gecko C6, KDE Wayland/GPU and daily-use acceptance remain separate,
guarded and subject to explicit authorization. The i915 runtime failure and
historical editor SIGTRAP remain unresolved risks.

## Pure Wayland frame development mode

`scripts/x11-development-fixture.py fresh-name --mode wayland-frame` adds
one fixed read-only executable, `tst_gecko_wayland_frame`, from the existing
standalone Wayland build. It runs app-less QImage composition tests only:
no Xvfb, Wayland compositor, Gecko host, EGL context or GPU is started. The
same containment probe, local failure semantics, artifact fingerprints and
production-acceptance prohibition apply. This does not test dmabuf import.

`fresh-name --mode wayland-dmabuf-admission` similarly mounts only the fixed
`tst_gecko_wayland_dmabuf` executable in addition to the X11 executables.
It tests layout budgets, descriptor duplication/moves/destruction and rejection
of non-sync-file fence impostors. It does not initialize EGL, allocate a real
dma-buf, validate a genuine fence transition, or prove GPU acceleration.
