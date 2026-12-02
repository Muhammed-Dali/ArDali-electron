# Immutable Debian 12 (bookworm, glibc 2.36) builder image for DaliNira's
# dedicated Firefox ESR 153.7.0esr runtime.
#
# Built once and exported as a single SHA-256-pinned rootfs archive
# (gecko-esr-builder-debian12-x86_64.tar.zst). Both Build A (local PC via
# bwrap --unshare-net) and Build B (GitHub Actions via bwrap --unshare-net)
# unpack that exact SHA-256-verified rootfs and compile completely offline at
# the identical canonical path /var/tmp/dalinira-gecko-release.
#
# Using Debian 12 (glibc 2.36) ensures the resulting Gecko runtime links
# against <= GLIBC_2.36 so a single verified runtime runs on Debian 12,
# Ubuntu 24.04, Fedora, and Arch Linux (matching .github/workflows/packages.yml).

ARG DEBIAN_BASE=debian:12-slim
FROM ${DEBIAN_BASE}

ARG DEBIAN_FRONTEND=noninteractive
ARG LLVM_MAJOR=20
ARG RUST_VERSION=1.99.0
ARG CBINDGEN_VERSION=0.29.4
ARG NODE_VERSION=22.14.0
ARG WASI_SDK_VERSION=25.0
ARG WASI_SDK_MAJOR=25
ARG WASI_SDK_SHA256=52640dde13599bf127a95499e61d6d640256119456d1af8897ab6725bcf3d89c
ARG CANONICAL_WORKDIR=/var/tmp/dalinira-gecko-release

# 1. Base Debian 12 build dependencies (glibc 2.36, libstdc++-12-dev, GTK3, X11, Wayland, audio).
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential bzip2 ca-certificates curl diffutils file findutils \
      gawk gnupg lsb-release m4 make nasm ninja-build patch perl pkg-config \
      procps python3 python3-dev python3-venv tar unzip xz-utils zip zstd \
      libtinfo6 libxml2 zlib1g-dev \
      libasound2-dev libatk1.0-dev libcairo2-dev libdbus-1-dev \
      libdbus-glib-1-dev libdrm-dev libegl-dev libfontconfig1-dev \
      libfreetype-dev libgbm-dev libgdk-pixbuf-2.0-dev libgl-dev \
      libglib2.0-dev libgtk-3-dev libice-dev libpango1.0-dev libpulse-dev \
      libsm-dev libwayland-dev libx11-dev libx11-xcb-dev libxcb-shm0-dev \
      libxcomposite-dev libxcursor-dev libxdamage-dev libxext-dev \
      libxfixes-dev libxi-dev libxkbcommon-dev libxrandr-dev libxrender-dev \
      libxt-dev libxtst-dev \
    && rm -rf /var/lib/apt/lists/*

# 2. Clang/LLD/LLVM >= 19 (required by Firefox ESR 153.7.0esr) from apt.llvm.org.
RUN install -d -m 0755 /etc/apt/keyrings \
    && curl --fail --location --proto '=https' --tlsv1.2 \
         https://apt.llvm.org/llvm-snapshot.gpg.key \
         | gpg --dearmor -o /etc/apt/keyrings/llvm-snapshot.gpg \
    && printf 'deb [signed-by=/etc/apt/keyrings/llvm-snapshot.gpg] https://apt.llvm.org/bookworm/ llvm-toolchain-bookworm-%s main\n' \
         "${LLVM_MAJOR}" > /etc/apt/sources.list.d/llvm.list \
    && apt-get update && apt-get install -y --no-install-recommends \
         "clang-${LLVM_MAJOR}" "lld-${LLVM_MAJOR}" "llvm-${LLVM_MAJOR}" \
         "libclang-${LLVM_MAJOR}-dev" \
    && rm -rf /var/lib/apt/lists/* \
    && for tool in clang clang++ ld.lld llvm-ar llvm-strip llvm-objdump llvm-nm llvm-config; do \
         ln -sfn "/usr/bin/${tool}-${LLVM_MAJOR}" "/usr/bin/${tool}"; \
       done \
    && test -x /usr/bin/clang && test -x /usr/bin/ld.lld

# 3. Node.js LTS (verified against official SHASUMS256.txt).
RUN set -eux; \
    tarball="node-v${NODE_VERSION}-linux-x64.tar.xz"; \
    curl --fail --location --proto '=https' --tlsv1.2 \
      -o "/tmp/${tarball}" "https://nodejs.org/dist/v${NODE_VERSION}/${tarball}"; \
    curl --fail --location --proto '=https' --tlsv1.2 \
      -o /tmp/SHASUMS256.txt "https://nodejs.org/dist/v${NODE_VERSION}/SHASUMS256.txt"; \
    (cd /tmp && grep "  ${tarball}$" SHASUMS256.txt | sha256sum -c -); \
    install -d /usr/local/node; \
    tar -C /usr/local/node --strip-components=1 -xf "/tmp/${tarball}"; \
    ln -sfn /usr/local/node/bin/node /usr/bin/node; \
    rm -f "/tmp/${tarball}" /tmp/SHASUMS256.txt; \
    /usr/bin/node --version

# 4. Pinned Rust toolchain (installed under /opt/dalinira-toolchains/rustup so
#    run_gecko_esr_in_rootfs.sh copies it verbatim into WORKDIR/rustup, while
#    /usr/bin/rustc and /usr/bin/cargo are rustup proxies respecting RUSTUP_HOME).
RUN set -eux; \
    export RUSTUP_HOME=/opt/dalinira-toolchains/rustup; \
    export CARGO_HOME=/tmp/cargo-bootstrap; \
    curl --fail --location --proto '=https' --tlsv1.2 \
      -o /tmp/rustup-init https://static.rust-lang.org/rustup/dist/x86_64-unknown-linux-gnu/rustup-init; \
    curl --fail --location --proto '=https' --tlsv1.2 \
      -o /tmp/rustup-init.sha256 https://static.rust-lang.org/rustup/dist/x86_64-unknown-linux-gnu/rustup-init.sha256; \
    echo "$(awk '{print $1}' /tmp/rustup-init.sha256)  /tmp/rustup-init" | sha256sum -c -; \
    chmod 0755 /tmp/rustup-init; \
    /tmp/rustup-init -y --no-modify-path --profile minimal --default-toolchain "${RUST_VERSION}-x86_64-unknown-linux-gnu"; \
    mv "${RUSTUP_HOME}/toolchains/${RUST_VERSION}-x86_64-unknown-linux-gnu" \
       "${RUSTUP_HOME}/toolchains/stable-x86_64-unknown-linux-gnu"; \
    sed -i 's/^default_toolchain = .*/default_toolchain = "stable-x86_64-unknown-linux-gnu"/' \
       "${RUSTUP_HOME}/settings.toml"; \
    install -m 0755 "${CARGO_HOME}/bin/rustup" /usr/bin/rustup; \
    for proxy in rustc cargo; do ln -sfn /usr/bin/rustup "/usr/bin/${proxy}"; done; \
    CC=/usr/bin/clang \
    CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER=/usr/bin/clang \
    RUSTUP_TOOLCHAIN="${RUSTUP_HOME}/toolchains/stable-x86_64-unknown-linux-gnu" \
      /usr/bin/cargo install --locked --version "${CBINDGEN_VERSION}" --root /usr/local cbindgen; \
    install -m 0755 /usr/local/bin/cbindgen /usr/bin/cbindgen; \
    rm -rf /tmp/rustup-init /tmp/rustup-init.sha256 "${CARGO_HOME}" /usr/local/bin/cbindgen; \
    /usr/bin/rustc --version; \
    RUSTUP_TOOLCHAIN="${RUSTUP_HOME}/toolchains/stable-x86_64-unknown-linux-gnu" /usr/bin/rustc --version; \
    /usr/bin/cbindgen --version

# 5. Pinned wasi-sdk for RLBox wasm-sandboxed third-party libraries
#    (matches packaging/gecko-esr/mozconfig without modifying the recipe).
RUN set -eux; \
    tarball="wasi-sdk-${WASI_SDK_VERSION}-x86_64-linux.tar.gz"; \
    url="https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-${WASI_SDK_MAJOR}/${tarball}"; \
    curl --fail --location --proto '=https' --tlsv1.2 -o "/tmp/${tarball}" "${url}"; \
    echo "${WASI_SDK_SHA256}  /tmp/${tarball}" | sha256sum -c -; \
    printf '%s\n' "${WASI_SDK_SHA256}" > /tmp/wasi-sdk.sha256; \
    install -d /opt/dalinira-toolchains/wasi-toolchain /opt/dalinira-toolchains/wasi-bin; \
    tar -C /opt/dalinira-toolchains/wasi-toolchain --strip-components=1 -xzf "/tmp/${tarball}"; \
    install -d /opt/dalinira-toolchains/wasi-toolchain/usr/share; \
    ln -sfn ../../share/wasi-sysroot /opt/dalinira-toolchains/wasi-toolchain/usr/share/wasi-sysroot; \
    install -m 0644 /tmp/wasi-sdk.sha256 /opt/dalinira-toolchains/wasi-toolchain/wasi-sdk.sha256; \
    /opt/dalinira-toolchains/wasi-toolchain/bin/clang --version; \
    printf '#!/bin/sh\nexec %s/wasi-toolchain/bin/clang --sysroot=%s/wasi-toolchain/usr/share/wasi-sysroot "$@"\n' \
      "${CANONICAL_WORKDIR}" "${CANONICAL_WORKDIR}" > /opt/dalinira-toolchains/wasi-bin/wasm-cc; \
    printf '#!/bin/sh\nexec %s/wasi-toolchain/bin/clang++ --sysroot=%s/wasi-toolchain/usr/share/wasi-sysroot "$@"\n' \
      "${CANONICAL_WORKDIR}" "${CANONICAL_WORKDIR}" > /opt/dalinira-toolchains/wasi-bin/wasm-cxx; \
    chmod 0755 /opt/dalinira-toolchains/wasi-bin/wasm-cc /opt/dalinira-toolchains/wasi-bin/wasm-cxx; \
    rm -f "/tmp/${tarball}" /tmp/wasi-sdk.sha256

# Canonical mountpoints used inside bwrap on both Build A and Build B.
RUN install -d -m 0755 /src/DaliNira /var/tmp/dalinira-gecko-release /home/builder
