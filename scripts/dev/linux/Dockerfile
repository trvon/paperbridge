# Builds and tests the C++ program as the Linux release does. See test.sh.
FROM ubuntu:22.04
ARG LLVM=20 ZIG=0.15.2 PYTHON=3.12
ENV DEBIAN_FRONTEND=noninteractive
SHELL ["/bin/bash", "-euo", "pipefail", "-c"]
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates curl git gnupg make ninja-build perl pkg-config python3-pip xz-utils file binutils procps \
 && curl -fsSL --retry 5 --retry-delay 2 --retry-all-errors https://apt.llvm.org/llvm-snapshot.gpg.key -o /etc/apt/trusted.gpg.d/llvm.asc \
 && echo "deb http://apt.llvm.org/jammy/ llvm-toolchain-jammy-$LLVM main" > /etc/apt/sources.list.d/llvm.list \
 && apt-get update && apt-get install -y --no-install-recommends \
      clang-$LLVM lld-$LLVM llvm-$LLVM libc++-$LLVM-dev libc++abi-$LLVM-dev \
 && pip3 install --no-cache-dir uv \
 && uv python install "$PYTHON" \
 && ln -s "$(uv python find "$PYTHON")" /usr/local/bin/python3 \
 && uv pip install --system --break-system-packages --python /usr/local/bin/python3 'conan==2.*' 'meson==1.*' 'cmake==3.*' \
 && ln -s "$(dirname "$(readlink -f /usr/local/bin/python3)")"/{conan,meson,cmake} /usr/local/bin/ \
 && curl -fsSL --retry 5 --retry-delay 2 --retry-all-errors "https://ziglang.org/download/$ZIG/zig-$(uname -m)-linux-$ZIG.tar.xz" | tar xJ -C /opt \
 && ln -s /opt/zig-*/zig /usr/local/bin/zig \
 && for tool in clang clang++ lld ld.lld llvm-ar llvm-ranlib llvm-strip llvm-objcopy; do \
      ln -s "/usr/bin/$tool-$LLVM" "/usr/local/bin/$tool"; done
ENV CC=clang CXX=clang++
