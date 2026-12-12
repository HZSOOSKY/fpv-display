# Platform Setup Guide (macOS / Linux / Windows)

`fpv-display` は macOS を主眼に設計されていますが、`libusb` + `SDL3` + C++20 により Linux および Windows でもビルド・実行可能です。

---

## macOS (Apple Silicon / Intel)

### ドライバ設定
- **設定不要**です。TP-Link Archer T3U Plus などの対応アダプターを **USB 3.0 対応ポート** へ接続するだけで動作します。
- コールドプラグ直後に USB 2 で認識された場合も、アプリ起動時に自動で USB 3 モードへ切り替えます。

### ビルド手順
```bash
brew install cmake pkg-config libusb sdl3 ffmpeg
git submodule update --init third_party/kepyur
git -C third_party/kepyur submodule update --init third_party/wifi-sdr
git -C third_party/kepyur/third_party/wifi-sdr submodule update --init external/devourer

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./scripts/build-macos-app.sh   # 自己完結型 build/FPV Display.app を生成
```

---

## Linux (Ubuntu / Debian)

### 1. カーネルドライバの競合回避 & udev ルール
Linux カーネルの `rtw88_8822bu` ドライバがデバイスを掴んでいる場合はアンロード／ブラックリスト化し、一般ユーザーから USB アクセスできるよう udev ルールを追加します：

```bash
# カーネルドライバの一時アンロード
sudo modprobe -r rtw88_8822bu 2>/dev/null || true

# 恒久的にブラックリスト化する場合
echo "blacklist rtw88_8822bu" | sudo tee /etc/modprobe.d/blacklist-rtw8822bu.conf

# udev ルール追加（TP-Link Archer T3U Plus / T4U v3 / T3U / Generic RTL8812BU/CU/EU）
sudo tee /etc/udev/rules.d/70-fpv-display.rules >/dev/null <<'EOF'
SUBSYSTEM=="usb", ATTR{idVendor}=="2357", ATTR{idProduct}=="0138", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="2357", ATTR{idProduct}=="0115", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="2357", ATTR{idProduct}=="012d", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="0bda", ATTR{idProduct}=="b812", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="0bda", ATTR{idProduct}=="c812", MODE="0666"
SUBSYSTEM=="usb", ATTR{idVendor}=="0bda", ATTR{idProduct}=="a81a", MODE="0666"
EOF
sudo udevadm control --reload-rules && sudo udevadm trigger
```

### 2. ビルド手順
```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake pkg-config libusb-1.0-0-dev zlib1g-dev \
  binutils-mipsel-linux-gnu xxd ffmpeg libx11-dev libxext-dev libxrandr-dev \
  libxi-dev libxfixes-dev libxcursor-dev libwayland-dev libxkbcommon-dev libgl-dev

# ディストロに libsdl3-dev が無い場合は -DFPV_FETCH_SDL3=ON で自動取得可能
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DFPV_FETCH_SDL3=ON
cmake --build build -j
ctest --test-dir build -R fpv_unit_tests --output-on-failure
```

---

## Windows (10 / 11 — MSYS2 / MinGW64)

### 1. WinUSB ドライバへの差し替え（初回のみ）
1. [Zadig](https://zadig.akeo.ie/) を起動し、メニューの **Options → List All Devices** にチェックを入れます。
2. プルダウンから `802.11ac NIC`（USB ID `2357 0138` 等）を選択します。
3. 置換先ドライバに **`WinUSB`** を選び、**Replace Driver** をクリックします。

### 2. ビルド手順（MSYS2 MinGW64 シェル）
```bash
pacman -S --needed mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-pkgconf \
  mingw-w64-x86_64-libusb mingw-w64-x86_64-sdl3 mingw-w64-x86_64-zlib mingw-w64-x86_64-ffmpeg

cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```
