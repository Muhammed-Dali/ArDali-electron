# System Dependencies and Sandbox Requirements — Gecko ESR Runtime

Runtime Version: Firefox ESR 153.7.0esr (x86_64)

## 1. System Shared Libraries (ELF Dependencies)

The runtime binaries (`firefox`, `plugin-container`, `libxul.so`, and auxiliary helpers) require standard Linux desktop runtime libraries:

| Dependency Category | Required System Packages (Arch / Debian-Ubuntu / Fedora) | Minimum Version / Notes |
|---------------------|----------------------------------------------------------|-------------------------|
| C/C++ Runtime       | `glibc`, `libgcc`, `libstdc++` (`libc6`, `libstdc++6`)   | Built on Debian 12 (`glibc 2.36`); measured ELF ceiling `GLIBC_2.35` |
| Windowing (X11)     | `libx11`, `libxcomposite`, `libxdamage`, `libxext`, `libxfixes`, `libxrandr`, `libxrender`, `libxi`, `libxcursor` | Standard Xorg client libs |
| Windowing (Wayland) | `wayland`                             | Dynamic backend support via `libmozwayland.so` |
| UI Toolkit          | `gtk3`, `gdk-pixbuf2`, `cairo`, `pango`, `at-spi2-core` | GTK >= 3.14 |
| Font & Text Layout  | `fontconfig`, `freetype2`             | System fonts fallback   |
| Audio Subsystem     | `alsa-lib`, `libpulse`                | PulseAudio and PipeWire Pulse compatibility |
| Graphics & GPU Accel| `mesa`, `libglvnd`                    | EGL / GLX / Vulkan hardware acceleration |
| Inter-Process Comm  | `dbus`                                | Host notification & accessibility bus |

## 2. Bundled Shared Libraries

Gecko ships its own private, isolated copies of security-sensitive libraries in the GRE root directory (`/usr/lib/dalinira-browser/gecko/`):
- `libnss3.so`, `libnssutil3.so`, `libsmime3.so`, `libssl3.so` (Network Security Services)
- `libnspr4.so`, `libplc4.so`, `libplds4.so` (Netscape Portable Runtime)
- `libmozsqlite3.so` (Mozilla custom SQLite build)
- `libmozsandbox.so` (Linux namespace and seccomp-bpf sandbox)
- `libgkcodecs.so`, `libmozavcodec.so`, `libmozavutil.so` (Media codec decoders)
- `libfreeblpriv3.so`, `libsoftokn3.so` (Cryptographic modules)

When resolving dependencies, DaliNira sets `LD_LIBRARY_PATH` or uses embedded runpaths to prefer the bundled GRE libraries over system libraries.

## 3. Kernel and Security Requirements

To ensure full browser process isolation without weakening security:
- **User Namespaces**: `kernel.unprivileged_userns_clone = 1` (or modern kernel default where unprivileged user namespaces are available).
- **Seccomp Filters**: `CONFIG_SECCOMP=y` and `CONFIG_SECCOMP_FILTER=y` for process syscall containment.
- **IPC Sockets**: POSIX domain sockets (`AF_UNIX`) in `$XDG_RUNTIME_DIR/dalinira-gecko-*/host.sock` with restrictive `0700` permissions.
- **Temporary Storage**: Standard sticky `/tmp` or `$XDG_RUNTIME_DIR` for transient session data.

## 4. Exclusion of Retired Engines

Verification confirms:
- **No QtWebEngine / Chromium**: `libQt6WebEngineCore.so`, `QtWebEngineProcess`, and related dependencies are completely absent.
- **No WebKitGTK**: `libwebkit2gtk-4.1.so`, `libjavascriptcoregtk-4.1.so`, and related dependencies are completely absent.

