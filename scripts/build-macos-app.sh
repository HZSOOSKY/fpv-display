#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Package fpv-display as a self-contained macOS .app bundle ("build/FPV Display.app")
# with bundled SDL3 / libusb dylibs, generated AppIcon.icns, and ad-hoc code signing.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
APP_DIR="$BUILD_DIR/FPV Display.app"
CONTENTS="$APP_DIR/Contents"
MACOS_DIR="$CONTENTS/MacOS"
FW_DIR="$CONTENTS/Frameworks"
RES_DIR="$CONTENTS/Resources"

echo "==> Building fpv-display (Release)..."
cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$BUILD_DIR" --target fpv-display -j

echo "==> Creating bundle structure at $APP_DIR"
rm -rf "$APP_DIR"
mkdir -p "$MACOS_DIR" "$FW_DIR" "$RES_DIR"
cp "$ROOT/packaging/macos/Info.plist" "$CONTENTS/Info.plist"
cp "$BUILD_DIR/fpv-display" "$MACOS_DIR/fpv-display"
chmod +x "$MACOS_DIR/fpv-display"

# Recursively bundle non-system dylibs (Homebrew SDL3, libusb, etc.) and rewrite load paths.
bundle_dylibs() {
  local target="$1"
  local dep base dst
  local deps
  deps="$(otool -L "$target" | tail -n +2 | awk '{print $1}')"
  while IFS= read -r dep; do
    [[ -n "$dep" ]] || continue
    case "$dep" in
      /System/*|/usr/lib/*|@executable_path/*|@loader_path/*|@rpath/*)
        continue
        ;;
    esac
    if [[ ! -f "$dep" ]]; then
      echo "warning: dependency not found: $dep" >&2
      continue
    fi
    base="$(basename "$dep")"
    dst="$FW_DIR/$base"
    if [[ ! -f "$dst" ]]; then
      cp -L "$dep" "$dst"
      chmod 644 "$dst"
      install_name_tool -id "@executable_path/../Frameworks/$base" "$dst"
      bundle_dylibs "$dst"
    fi
    install_name_tool -change "$dep" "@executable_path/../Frameworks/$base" "$target"
  done <<< "$deps"
}

echo "==> Bundling dynamic libraries..."
bundle_dylibs "$MACOS_DIR/fpv-display"

# Verify no /opt/homebrew or /usr/local dependencies remain
echo "==> Verifying dynamic library linkage..."
for bin in "$MACOS_DIR/fpv-display" "$FW_DIR"/*.dylib; do
  [[ -e "$bin" ]] || continue
  if otool -L "$bin" | tail -n +2 | awk '{print $1}' | grep -qE '^(/opt/homebrew|/usr/local)'; then
    echo "error: non-relocated dylib reference in $bin:" >&2
    otool -L "$bin" >&2
    exit 1
  fi
done

# Generate a clean AppIcon.icns directly using Python stdlib (PNG-in-ICNS format, no iconutil dependency)
if command -v python3 >/dev/null 2>&1; then
  echo "==> Generating AppIcon.icns..."
  python3 - "$RES_DIR/AppIcon.icns" <<'PY'
import math, struct, sys, zlib

out_icns = sys.argv[1]

def encode_png(w, h, pixels):
    raw = bytearray()
    row_len = w * 4
    for y in range(h):
        raw.append(0)
        raw.extend(pixels[y * row_len:(y + 1) * row_len])
    comp = zlib.compress(bytes(raw), 6)
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff)
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", comp) + chunk(b"IEND", b"")

def render_icon(size):
    buf = bytearray(size * size * 4)
    cx = cy = size * 0.5
    rad = size * 0.44
    for y in range(size):
        ny = (y + 0.5 - cy) / rad
        for x in range(size):
            nx = (x + 0.5 - cx) / rad
            d_sq = (abs(nx) ** 4.2 + abs(ny) ** 4.2) ** (1.0 / 4.2)
            idx = (y * size + x) * 4
            if d_sq > 1.02:
                continue
            alpha = 255 if d_sq <= 0.98 else int(255 * max(0.0, (1.02 - d_sq) / 0.04))
            t = (ny + 1.0) * 0.5
            r = int(14 + 14 * (1.0 - t))
            g = int(24 + 34 * (1.0 - t))
            b = int(42 + 52 * (1.0 - t))
            if 0.91 < d_sq <= 0.98:
                r, g, b = min(255, r + 35), min(255, g + 70), min(255, b + 110)
            wy = ny + 0.10
            dist = math.hypot(nx, wy)
            ang = math.atan2(-wy, nx)
            if 0.35 * math.pi < ang < 0.65 * math.pi:
                for ring in (0.34, 0.52, 0.70):
                    if abs(dist - ring) < 0.042:
                        r, g, b = 85, 225, 255
            gx = abs(nx)
            gy = ny - 0.16
            if gx < 0.66 and -0.24 < gy < 0.24:
                if not (gx < 0.12 and gy > 0.08):
                    r, g, b = 228, 240, 252
                    lx = gx - 0.34
                    ly = gy
                    if (lx / 0.23) ** 2 + (ly / 0.15) ** 2 < 1.0:
                        r, g, b = 18, 92, 130
                        if (lx + 0.06) ** 2 + (ly + 0.04) ** 2 < 0.008:
                            r, g, b = 140, 240, 255
            buf[idx] = r
            buf[idx + 1] = g
            buf[idx + 2] = b
            buf[idx + 3] = alpha
    return buf

def upscale2x(src, sz):
    out = bytearray((sz * 2) * (sz * 2) * 4)
    for y in range(sz):
        row = src[y * sz * 4:(y + 1) * sz * 4]
        doubled = bytearray(sz * 2 * 4)
        for x in range(sz):
            px = row[x * 4:(x + 1) * 4]
            doubled[x * 8:x * 8 + 4] = px
            doubled[x * 8 + 4:x * 8 + 8] = px
        out[(y * 2) * sz * 8:(y * 2 + 1) * sz * 8] = doubled
        out[(y * 2 + 1) * sz * 8:(y * 2 + 2) * sz * 8] = doubled
    return out

rendered = {}
for sz in (16, 32, 64, 128, 256, 512):
    rendered[sz] = render_icon(sz)
rendered[1024] = upscale2x(rendered[512], 512)

chunks = bytearray()
for tag, sz in [
    (b"icp4", 16), (b"ic11", 32), (b"icp5", 32), (b"ic12", 64), (b"icp6", 64),
    (b"ic07", 128), (b"ic13", 256), (b"ic08", 256), (b"ic14", 512), (b"ic09", 512), (b"ic10", 1024),
]:
    png = encode_png(sz, sz, rendered[sz])
    chunks.extend(tag + struct.pack(">I", 8 + len(png)) + png)

with open(out_icns, "wb") as f:
    f.write(b"icns" + struct.pack(">I", 8 + len(chunks)) + chunks)
PY
fi

echo "==> Ad-hoc code signing..."
codesign --force --deep --sign - "$APP_DIR"

echo "==> Done: $APP_DIR"
echo "    Launch with: open \"$APP_DIR\""
