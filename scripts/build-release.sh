#!/usr/bin/env bash
set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
DOCKER_HOST_SSH=${PS4_DOCKER_HOST:-docker}
OUT_DIR="$ROOT/build/ps4"
VERSION=$(tr -d '[:space:]' < "$ROOT/VERSION")
APP_VER=$VERSION
CONTENT_ID="IV0000-ORBC00001_00-ORBISCAST0000000"

if [[ ! "$VERSION" =~ ^[0-9]{2}\.[0-9]{2}$ ]]; then
  echo "VERSION must be numeric XX.YY; got '$VERSION'" >&2
  exit 1
fi

: "${ORBISCAST_GOOGLE_CLIENT_ID:?Set ORBISCAST_GOOGLE_CLIENT_ID and ORBISCAST_GOOGLE_CLIENT_SECRET to a Google TV and Limited Input OAuth client (see README)}"
: "${ORBISCAST_GOOGLE_CLIENT_SECRET:?Set ORBISCAST_GOOGLE_CLIENT_SECRET (see README)}"
export ORBISCAST_GOOGLE_CLIENT_ID ORBISCAST_GOOGLE_CLIENT_SECRET

# Tells two builds of the same version apart, so the app knows when to replace a running daemon.
BUILD=$({ git -C "$ROOT" rev-parse HEAD; git -C "$ROOT" diff HEAD; } | shasum -a 256 | cut -c1-12)

mkdir -p "$OUT_DIR"
TMP_STAGE=$(mktemp -d)
trap 'rm -rf "$TMP_STAGE"' EXIT
python3 "$ROOT/scripts/embed-web.py" "$TMP_STAGE/generated"

COPYFILE_DISABLE=1 tar -czf - -C "$ROOT" src ps5 plugin launcher assets third_party scripts -C "$TMP_STAGE" generated | ssh -o BatchMode=yes "$DOCKER_HOST_SSH" "
  set -euo pipefail
  docker run --rm -v /tmp/orbiscast-rel:/work ps4-stream-builder:latest bash -c 'rm -rf /work/* && chmod 777 /work' 2>/dev/null || mkdir -p /tmp/orbiscast-rel
  tar -xzf - -C /tmp/orbiscast-rel
  docker run --rm -v /tmp/orbiscast-rel:/work \
    -e PS4_PAYLOAD_SDK=/opt/ps4-payload-sdk/ps4-payload-sdk \
    -e PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk/ps5-payload-sdk \
    -e OO_PS4_TOOLCHAIN=/opt/OpenOrbis-PS4-Toolchain/OpenOrbis/PS4Toolchain \
    -e GOLDHEN_SDK=/opt/GoldHEN_Plugins_SDK \
    -e DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 \
    ps4-stream-builder:latest bash -c '
      set -euo pipefail
      mkdir -p /work/out /work/stage/sce_sys/about /work/stage/sce_module

      echo \"=== [1/4] Building orbiscast-daemon.elf (PS4) ===\"
      AR_BIN=\$(command -v llvm-ar || command -v ar)
      CC=\"\$PS4_PAYLOAD_SDK/bin/orbis-clang\" AR=\"\$AR_BIN\" BEARSSL_DIR=/work/third_party/bearssl \
        bash /work/scripts/build-bearssl.sh /work/out/libbearssl-ps4.a /work/out/bearssl-ps4-obj
      VO_AACENC_LIB=/opt/vo-aacenc/lib/libvo-aacenc.a BEARSSL_LIB=/work/out/libbearssl-ps4.a \
        ORBISCAST_VERSION=$VERSION ORBISCAST_BUILD=$BUILD bash /work/scripts/build-ps4.sh /work/generated/include /work/out/orbiscast-daemon.elf
      OBJDUMP=\$(command -v llvm-objdump || command -v objdump || echo \$PS4_PAYLOAD_SDK/bin/llvm-objdump)
      \$OBJDUMP -d --disassemble-symbols=__kernel_init /work/out/orbiscast-daemon.elf > /tmp/kinit.dis
      for fw in 0x13520000 0x14000000 0x14020000 0x14040000; do
        grep -qi \"\$fw\" /tmp/kinit.dis || { echo \"ERROR: PS4_PAYLOAD_SDK missing \$fw in __kernel_init (update to ps4-payload-dev/sdk ec40489+)\" >&2; exit 1; }
      done
      rm -f /tmp/kinit.dis

      echo \"=== [2/4] Building orbiscast_audio_tap.prx (PS4) ===\"
      TC=\$OO_PS4_TOOLCHAIN
      GH=\$GOLDHEN_SDK
      clang -D__FINAL__=1 --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -Wall -Wextra \
        -D__USE_PRINTF__ -D_BSD_SOURCE=1 -D__BSD_VISIBLE=1 -D__PS4__=1 -DOO=1 -D__OPENORBIS__=1 \
        -isysroot \$TC -isystem \$TC/include -I\$GH/include -I/work/src/audio \
        -c /work/plugin/orbiscast_audio_tap.c -o /work/out/audio_tap.o
      ld.lld -m elf_x86_64 -pie -e _init --script \$TC/link.x --eh-frame-hdr \
        -L\$TC/lib -L\$GH \
        \$GH/build/crtprx.o /work/out/audio_tap.o \
        -lSceLibcInternal -lGoldHEN_Hook -lkernel -lSceSysmodule \
        -o /work/out/audio_tap.elf
      \$TC/bin/linux/create-fself -in /work/out/audio_tap.elf --out /work/out/audio_tap.oelf --lib /work/out/orbiscast_audio_tap.prx --paid 0x3800000000000011

      echo \"=== [3/4] Building OrbisCast .pkg (PS4) ===\"
      clang --target=x86_64-pc-freebsd12-elf -fPIC -funwind-tables -O2 -Wall -Wextra \
        -DORBISCAST_VERSION=\\\"$VERSION\\\" -DORBISCAST_BUILD=\\\"$BUILD\\\" \
        -DORBISCAST_GOOGLE_CLIENT_ID=\\\"$ORBISCAST_GOOGLE_CLIENT_ID\\\" \
        -DORBISCAST_GOOGLE_CLIENT_SECRET=\\\"$ORBISCAST_GOOGLE_CLIENT_SECRET\\\" \
        -isysroot \$TC -isystem \$TC/include \
        -c /work/launcher/main.c -o /work/out/launcher.o
      ld.lld -m elf_x86_64 -pie --script \$TC/link.x --eh-frame-hdr \
        -L\$TC/lib /work/out/launcher.o \$TC/lib/crt1.o \
        -lc -lm -lkernel -lSceNet -lSceHttp -lSceSsl -lSceImeDialog -lScePad -lSceUserService -lSceSystemService -lSceSysmodule -lSceCommonDialog -lSceWebBrowserDialog -lSceMsgDialog -lSceVideoOut \
        -o /work/out/launcher.elf
      \$TC/bin/linux/create-fself -in /work/out/launcher.elf --out /work/out/launcher.oelf --eboot /work/stage/eboot.bin --paid 0x3800000000000011

      PKGT=\$TC/bin/linux/PkgTool.Core
      \$PKGT sfo_new /work/stage/sce_sys/param.sfo
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo APP_TYPE --type Integer --maxsize 4 --value 1
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo APP_VER --type Utf8 --maxsize 8 --value $APP_VER
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo ATTRIBUTE --type Integer --maxsize 4 --value 0
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo CATEGORY --type Utf8 --maxsize 4 --value gd
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo CONTENT_ID --type Utf8 --maxsize 48 --value $CONTENT_ID
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo SYSTEM_VER --type Integer --maxsize 4 --value 0
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo TITLE --type Utf8 --maxsize 128 --value OrbisCast
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo TITLE_ID --type Utf8 --maxsize 12 --value ORBC00001
      \$PKGT sfo_setentry /work/stage/sce_sys/param.sfo VERSION --type Utf8 --maxsize 8 --value $APP_VER

      cp /work/assets/icon0.png /work/stage/sce_sys/icon0.png
      cp /work/assets/pic1.png /work/stage/sce_sys/pic1.png
      cp \$TC/src/modules/libc.prx /work/stage/sce_module/libc.prx
      cp \$TC/src/modules/libSceFios2.prx /work/stage/sce_module/libSceFios2.prx
      cp \$TC/samples/dialogs/sce_sys/about/right.sprx /work/stage/sce_sys/about/right.sprx
      cp /work/assets/fonts/inter-regular.ttf /work/stage/oc_font_reg.ttf
      cp /work/assets/fonts/inter-semibold.ttf /work/stage/oc_font_sb.ttf
      cp /work/generated/pages/index.html /work/stage/oc_index.html
      cp /work/generated/pages/app.html /work/stage/oc_app.html
      cp /work/generated/pages/overlay.html /work/stage/oc_overlay.html
      cp /work/generated/pages/oauth.js /work/stage/oc_oauth.js
      cp /work/out/orbiscast-daemon.elf /work/stage/orbiscast-daemon.elf
      cp /work/out/orbiscast_audio_tap.prx /work/stage/orbiscast_audio_tap.prx

      \$TC/bin/linux/create-gp4 -out /work/stage/pkg.gp4 --content-id=$CONTENT_ID \
        --files \"eboot.bin sce_sys/param.sfo sce_sys/icon0.png sce_sys/pic1.png sce_sys/about/right.sprx sce_module/libc.prx sce_module/libSceFios2.prx orbiscast-daemon.elf orbiscast_audio_tap.prx oc_font_reg.ttf oc_font_sb.ttf oc_index.html oc_app.html oc_overlay.html oc_oauth.js\"
      (cd /work/stage && \$PKGT pkg_build /work/stage/pkg.gp4 /work/out)
      mv /work/out/$CONTENT_ID.pkg /work/out/OrbisCast-v$VERSION.pkg
      \$PKGT pkg_validate /work/out/OrbisCast-v$VERSION.pkg

      echo \"=== [4/4] Building orbiscast-ps5.elf (PS5 Experimental) ===\"
      CC=\"\$PS5_PAYLOAD_SDK/bin/prospero-clang\" AR=\"\$AR_BIN\" BEARSSL_DIR=/work/third_party/bearssl \
        bash /work/scripts/build-bearssl.sh /work/out/libbearssl-ps5.a /work/out/bearssl-ps5-obj
      VO_AACENC_LIB=/opt/vo-aacenc/lib/libvo-aacenc-ps5.a BEARSSL_LIB=/work/out/libbearssl-ps5.a \
        ORBISCAST_VERSION=$VERSION ORBISCAST_BUILD=$BUILD bash /work/scripts/build-ps5.sh /work/generated/include /work/out/orbiscast-ps5.elf
      python3 /work/scripts/verify_ps5_elf.py /work/out/orbiscast-ps5.elf
      readelf -h /work/out/orbiscast-ps5.elf | grep -E \"Class:|Data:|OS/ABI:|Type:|Machine:|Entry point\"
      \$PS5_PAYLOAD_SDK/bin/llvm-nm /work/out/orbiscast-ps5.elf | grep -E \"ps4_rtmp_bridge_start|orbiscast_audio_feed_f32le|voGetAACEncAPI\" | head -n 10

      ls -lh /work/out/orbiscast-daemon.elf /work/out/orbiscast_audio_tap.prx /work/out/OrbisCast-v$VERSION.pkg /work/out/orbiscast-ps5.elf
    '
"

scp -q "$DOCKER_HOST_SSH:/tmp/orbiscast-rel/out/orbiscast-daemon.elf" "$OUT_DIR/"
scp -q "$DOCKER_HOST_SSH:/tmp/orbiscast-rel/out/orbiscast_audio_tap.prx" "$OUT_DIR/"
scp -q "$DOCKER_HOST_SSH:/tmp/orbiscast-rel/out/OrbisCast-v$VERSION.pkg" "$OUT_DIR/"
scp -q "$DOCKER_HOST_SSH:/tmp/orbiscast-rel/out/orbiscast-ps5.elf" "$OUT_DIR/"
cp "$OUT_DIR/OrbisCast-v$VERSION.pkg" "$OUT_DIR/orbiscast-ps4.pkg"
(cd "$OUT_DIR" && shasum -a 256 orbiscast-daemon.elf orbiscast_audio_tap.prx "OrbisCast-v$VERSION.pkg" orbiscast-ps4.pkg orbiscast-ps5.elf > SHA256SUMS.txt)
cat "$OUT_DIR/SHA256SUMS.txt"
