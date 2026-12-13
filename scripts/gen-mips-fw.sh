#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Assemble wifi-sdr's on-chip MIPS16e2 RX streamer programs (stream8822b.S, stream8822c.S)
# into C header arrays under generated/wsdr_fw/ using Docker (binutils-mipsel-linux-gnu),
# so macOS native builds do not need a local MIPS cross-assembler.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
FW_SRC_8822B="$ROOT/src/fw"
FW_SRC_8822C="$ROOT/third_party/kepyur/third_party/wifi-sdr/src/fw"
FW_OUT="$ROOT/generated/wsdr_fw"
mkdir -p "$FW_OUT"

if [[ ! -f "$FW_SRC_8822B/stream8822b.S" || ! -f "$FW_SRC_8822C/stream8822c.S" ]]; then
  echo "error: firmware sources not found. Ensure submodules are initialized:" >&2
  echo "  git submodule update --init third_party/kepyur" >&2
  echo "  git -C third_party/kepyur submodule update --init third_party/wifi-sdr" >&2
  echo "  git -C third_party/kepyur/third_party/wifi-sdr submodule update --init external/devourer" >&2
  exit 1
fi

if command -v mipsel-linux-gnu-as >/dev/null 2>&1 && command -v xxd >/dev/null 2>&1; then
  echo "Assembling MIPS16e2 firmware locally with mipsel-linux-gnu-as..."
  assemble_one() {
    local src_dir="$1" name="$2" addr="$3"
    mipsel-linux-gnu-as -EL -march=mips32r2 -mips16 -mmips16e2 "$src_dir/${name}.S" -o "$FW_OUT/${name}.o"
    mipsel-linux-gnu-ld -EL -Ttext="$addr" -e _start -o "$FW_OUT/${name}.elf" "$FW_OUT/${name}.o"
    mipsel-linux-gnu-objcopy -O binary -j .text "$FW_OUT/${name}.elf" "$FW_OUT/${name}.bin"
    (cd "$FW_OUT" && xxd -i "${name}.bin" "${name}.h")
    rm -f "$FW_OUT/${name}.o" "$FW_OUT/${name}.elf" "$FW_OUT/${name}.bin"
  }
  assemble_one "$FW_SRC_8822B" stream8822b 0x80000230
  assemble_one "$FW_SRC_8822C" stream8822c 0x8003003c
  echo "Generated $FW_OUT/stream8822b.h and $FW_OUT/stream8822c.h"
  exit 0
fi

echo "Assembling MIPS16e2 firmware via Docker (debian:bookworm-slim + binutils-mipsel-linux-gnu)..."
docker run --rm \
  -v "$FW_SRC_8822B:/src_b:ro" \
  -v "$FW_SRC_8822C:/src_c:ro" \
  -v "$FW_OUT:/out" \
  debian:bookworm-slim \
  bash -ceu '
    apt-get update -qq >/dev/null
    apt-get install -y -qq --no-install-recommends binutils-mipsel-linux-gnu xxd >/dev/null
    assemble_one() {
      local src_dir="$1" name="$2" addr="$3"
      mipsel-linux-gnu-as -EL -march=mips32r2 -mips16 -mmips16e2 "${src_dir}/${name}.S" -o "/tmp/${name}.o"
      mipsel-linux-gnu-ld -EL -Ttext="$addr" -e _start -o "/tmp/${name}.elf" "/tmp/${name}.o"
      mipsel-linux-gnu-objcopy -O binary -j .text "/tmp/${name}.elf" "/tmp/${name}.bin"
      (cd /tmp && xxd -i "${name}.bin" "/out/${name}.h")
    }
    assemble_one /src_b stream8822b 0x80000230
    assemble_one /src_c stream8822c 0x8003003c
  '

echo "Generated $FW_OUT/stream8822b.h and $FW_OUT/stream8822c.h"
