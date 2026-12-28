# The image scripts/build-release.sh runs in. Build it on the Docker host:
#   docker build --platform linux/amd64 -t ps4-stream-builder:latest scripts/builder
# PkgTool.Core loads OpenSSL 1.1, which later releases no longer ship.
FROM ubuntu:20.04 AS openssl11
RUN apt-get update && apt-get install -y --no-install-recommends libssl1.1

FROM ubuntu:24.04

ARG PS4_PAYLOAD_SDK_COMMIT=ec404898c2829712d9b774cbf5ee6ad5c388a949
ARG PS5_PAYLOAD_SDK_VERSION=v0.50
ARG PS5_PAYLOAD_SDK_SHA256=2993a69e52fea04a32bf1753318fc60b3f918ab635bdf946870e7d1849557bb2
ARG OPENORBIS_VERSION=v0.5.4
ARG OPENORBIS_SHA256=3c7cd5bb593ca74fa1c13fd59f3938dc0fc07985167f7275063019e63abe4526
ARG GOLDHEN_SDK_COMMIT=bcea3c7ef01dac6d7f9f49ebf9e90fe66d86f5f7
ARG VO_AACENC_COMMIT=a277487e051e92e99a532294eed3c673f4d879f2

ENV PS4_PAYLOAD_SDK=/opt/ps4-payload-sdk/ps4-payload-sdk \
    PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk/ps5-payload-sdk \
    OO_PS4_TOOLCHAIN=/opt/OpenOrbis-PS4-Toolchain/OpenOrbis/PS4Toolchain \
    GOLDHEN_SDK=/opt/GoldHEN_Plugins_SDK \
    DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 \
    PATH=/usr/lib/llvm-18/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

SHELL ["/bin/bash", "-euo", "pipefail", "-c"]

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      binutils ca-certificates clang-18 curl file git libstdc++6 lld-18 llvm-18 make python3 unzip zlib1g \
 && rm -rf /var/lib/apt/lists/*

RUN fetch() { git init -q "$2" && git -C "$2" fetch -q --depth 1 "https://github.com/$1" "$3" && git -C "$2" checkout -q FETCH_HEAD; } \
 && fetch ps4-payload-dev/sdk /tmp/ps4sdk "$PS4_PAYLOAD_SDK_COMMIT" \
 && make -C /tmp/ps4sdk DESTDIR="$PS4_PAYLOAD_SDK" install >/dev/null \
 && fetch GoldHEN/GoldHEN_Plugins_SDK "$GOLDHEN_SDK" "$GOLDHEN_SDK_COMMIT" \
 && fetch mstorsjo/vo-aacenc /opt/vo-aacenc/src "$VO_AACENC_COMMIT" \
 && rm -rf /tmp/ps4sdk

RUN curl -fsSL -o /tmp/ps5.zip "https://github.com/ps5-payload-dev/sdk/releases/download/$PS5_PAYLOAD_SDK_VERSION/ps5-payload-sdk.zip" \
 && echo "$PS5_PAYLOAD_SDK_SHA256  /tmp/ps5.zip" | sha256sum -c - \
 && mkdir -p /opt/ps5-payload-sdk && unzip -q /tmp/ps5.zip -d /opt/ps5-payload-sdk \
 && curl -fsSL -o /tmp/oo.tar.gz "https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/releases/download/$OPENORBIS_VERSION/toolchain-llvm-18.tar.gz" \
 && echo "$OPENORBIS_SHA256  /tmp/oo.tar.gz" | sha256sum -c - \
 && mkdir -p /opt/OpenOrbis-PS4-Toolchain && tar -xzf /tmp/oo.tar.gz -C /opt/OpenOrbis-PS4-Toolchain \
 && chmod +x "$OO_PS4_TOOLCHAIN"/bin/linux/* \
 && rm /tmp/ps5.zip /tmp/oo.tar.gz

RUN make -C "$GOLDHEN_SDK" >/dev/null

# vo-aacenc has no cross build for these targets, so compile its C sources directly.
RUN cd /opt/vo-aacenc && mkdir include lib && cp src/common/include/*.h include/ \
 && for target in ps4 ps5; do \
      if [ "$target" = ps4 ]; then cc="$PS4_PAYLOAD_SDK/bin/orbis-clang"; lib=libvo-aacenc.a; \
      else cc="$PS5_PAYLOAD_SDK/bin/prospero-clang"; lib=libvo-aacenc-ps5.a; fi; \
      mkdir "obj-$target"; \
      for f in src/aacenc/src/*.c src/aacenc/basic_op/*.c src/common/cmnMemory.c; do \
        "$cc" -O2 -w -Isrc/common/include -Isrc/aacenc/inc -Isrc/aacenc/basic_op -c "$f" -o "obj-$target/$(basename "$f" .c).o"; \
      done; \
      llvm-ar rcs "lib/$lib" "obj-$target"/*.o; \
    done \
 && rm -rf obj-ps4 obj-ps5

COPY --from=openssl11 /usr/lib/x86_64-linux-gnu/libssl.so.1.1 /usr/lib/x86_64-linux-gnu/libcrypto.so.1.1 /usr/lib/x86_64-linux-gnu/

WORKDIR /work
