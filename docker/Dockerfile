# Build environment for the m68k Mac kernel and userland.
# Native arm64/amd64 Debian with the m68k-linux-gnu cross toolchain.
FROM debian:trixie

RUN apt-get update && apt-get install -y --no-install-recommends \
        gcc-m68k-linux-gnu g++-m68k-linux-gnu binutils-m68k-linux-gnu \
        libc6-dev-m68k-cross \
        build-essential bc bison flex libssl-dev libelf-dev cpio kmod \
        rsync xz-utils bzip2 curl ca-certificates file python3 \
        hfsplus e2fsprogs \
    && rm -rf /var/lib/apt/lists/*

ENV ARCH=m68k CROSS_COMPILE=m68k-linux-gnu-
WORKDIR /work
