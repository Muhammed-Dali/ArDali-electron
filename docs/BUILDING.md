# Building DaliNira Browser

DaliNira uses Mozilla Gecko as its sole browser engine. The native interface
uses Qt Widgets; the dedicated Gecko host runs in a separate sandboxed process.

## Dependencies

The application requires CMake 3.20+, a C++20 compiler, Ninja, pkg-config,
Python 3, Node.js, SQLite3, OpenSSL, libpsl, xcb and xcb-res. Required Qt 6.4+
modules are Core, Gui, Widgets, PrintSupport, Network, Svg, Concurrent, DBus and
Qml. Qml evaluates PAC scripts inside the restricted `dalinira-pac-sandbox`
helper; it is not a browser engine. libsecret is detected optionally for the
credential vault's device keyring.

Media conversion/download features can use ffmpeg and yt-dlp. Pulse requires
an available system audio capture service. Keep the dedicated Gecko runtime's
own media, graphics and sandbox libraries available.

## Standard application build

Use the single application build directory `build/`:

```bash
# For a fresh checkout, explicitly select the dedicated Gecko development runtime.
export DALINIRA_GECKO_DEVELOPMENT_RUNTIME=/absolute/path/to/dedicated/gecko/runtime
./scripts/build-dalinira.sh
```

The build script preserves a configured build's cached runtime path. It builds
`build/dalinira-browser` without starting it. `DALINIRA_BUILD_JOBS` accepts 1, 2
or 3 (default 2).

Equivalent CMake commands:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DDALINIRA_GECKO_DEVELOPMENT_RUNTIME="$DALINIRA_GECKO_DEVELOPMENT_RUNTIME"
cmake --build build --target dalinira-browser --parallel 2
```

The runtime must pass `GeckoRuntime::validate`: trusted paths, dedicated
Nightly build, compatible version, required host files and update policy.
A system Firefox installation is not an automatic substitute. Never weaken
these checks or disable the Gecko sandbox to make a runtime start.

`npm start` builds and starts Gecko with the development configuration used by
`scripts/dev-linux.sh`. `DALINIRA_DEV_DRY_RUN=1 npm start` prints its plan and
starts nothing. Display support is checked by the Gecko backend; do not force
an unsupported display or replace the display guard.

## Tests

```bash
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure \
  -R '^browser-gecko-(host-package-no-test-hooks|navigation-confirmation-unit|audio-boundary-unit)$'
ctest --test-dir build --output-on-failure -R '^browser-engine-settings-scope$'
```

Sixteen application integration targets reuse `dalinira-browser-test-objects`.
Each compiles its own driver and links the shared application objects and their
libraries. Generated resources, DALI modules and privacy snapshots remain build
dependencies. Assertions stay enabled in test drivers even in Release builds.

CTest fixtures give tests private HOME/XDG directories and verify that user data
has not changed. Keep the Landlock/namespace isolation and health guards intact.
Do not start GUI, real-engine or external-site tests without authorization.
Existing historical STOP states must be reviewed through the existing workflow;
they must never be cleared simply to run a test.

Real-host diagnostics require an explicit test-hook build
(`-DDALINIRA_GECKO_TEST_HOOKS=ON`). Such builds deliberately refuse installation
and packaging. Prepare and run authorized GUI tests through
`scripts/safe-gui-test.sh --build-dir build` with the existing containment,
monitoring and network restrictions.

## Staged Gecko-only packaging

Supply an explicitly reviewed dedicated runtime. Test hooks must be off:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DDALINIRA_GECKO_TEST_HOOKS=OFF \
  -DDALINIRA_GECKO_RUNTIME_PACKAGE=/absolute/path/to/reviewed/gecko/runtime
cmake --build build --target dalinira-browser --parallel 2
DESTDIR="$PWD/build/package-stage" cmake --install build --prefix /usr
packaging/linux/validate-installed-package.sh --version 9.0.0 \
  --root "$PWD/build/package-stage" --no-start
```

This stages files only under `build/package-stage`; it does not replace the
installed application. Validation checks layout, libraries, version, runtime
trust/version/policy and the absence of diagnostic hooks without starting an
engine or GUI, but does not establish production provenance. The local Nightly
runtime is experimental and ineligible for production. Distribution packaging
requires the reviewed evidence described in the [Gecko runtime release plan](research/gecko/GECKO-RUNTIME-RELEASE-PLAN.md).
Real media, privacy and presentation behavior still requires authorized runtime tests.
