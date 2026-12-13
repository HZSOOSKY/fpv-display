# FPV Display (macOS / Native SDL3)

**[English](#english)** | **[日本語](#日本語)**

---

## English

A native, low-latency desktop FPV video receiver for macOS (with Linux and Windows build support) that turns cheap Realtek 88x2 USB Wi-Fi adapters—such as the **TP-Link Archer T3U Plus** (`RTL8822BU` / `RTL8812BU`)—into a 5.8 GHz SDR receiver for **Analog FPV (NTSC/PAL color)** and **HDZero** drone camera feeds.

Built on the DSP and radio engine from [gilankpam/kepyur](https://github.com/gilankpam/kepyur) and the raw-IQ streaming stack from [snokvist/wifi-sdr](https://github.com/snokvist/wifi-sdr) / [OpenIPC/devourer](https://github.com/OpenIPC/devourer), paired with a native **SDL3** (Metal backend on macOS) renderer featuring an interactive HUD, 48-channel picker, DVR recording, and PNG screenshots.

### Key Features

- **Analog (NTSC / PAL color) & HDZero**: 3-line adaptive comb filter (`COMB`, removes OSD color fringes), 5-direction edge-adaptive deinterlacing (`ELA`, smooths jagged text), DC blind-spot repair, and 40 MS/s wideband reception enabled by default.
- **Dual-Antenna Diversity**: Combine (`A+B`), Best (`Auto A/B`), or Single (`A`) antenna modes on 2T2R adapters.
- **Interactive UI & Persistence**: Clickable top toolbar (`SCAN` / `CH` / `REC` / `SHOT`), clickable detected-pilot chips, 6×8 (48-channel) visual channel picker, and automatic saving/restoring of your last channel and display settings.
- **DVR & Screenshots**: Hardware-friendly MP4 video recording (`ffmpeg` pipe with aspect-ratio metadata) and standalone zlib PNG screenshots saved to `~/Movies/FPV-Display/` (or `--output-dir`).
- **Automatic USB 3 Switching on macOS**: Cold-plugged RTL8822BU adapters that enumerate at USB 2 are automatically switched to USB 3 SuperSpeed (5 Gbps) on startup.
- **Self-Contained macOS `.app` Bundle**: One-command packaging script with bundled `SDL3`/`libusb`, generated icon, and ad-hoc signing.

### Supported Hardware

- **TP-Link Archer T3U Plus** (`2357:0138`, RTL8822BU) — verified on macOS (USB 3 / 40 MS/s continuous, 0 drops)
- **TP-Link Archer T3U** (`2357:012d`) / **Archer T4U v3** (`2357:0115`) / Generic RTL8812BU (`0bda:b812`)
- **Experimental (USB 2 only)**: RTL8812CU (`0bda:c812`) / RTL8812EU (`0bda:a81a`)
- *Note*: A **USB 3.0 (5 Gbps)** port/hub is required for continuous 20/40 MS/s video streaming. Automatic USB 2 → USB 3 mode switching runs on startup (disable with `--no-usb3-switch`).

### Building on macOS

#### 1. Dependencies (Homebrew)

```bash
brew install cmake pkg-config libusb sdl3 ffmpeg
```
*(Note: `ffmpeg` is optional and only needed for MP4 DVR recording.)*

#### 2. Initialize Submodules

```bash
git submodule update --init third_party/kepyur
git -C third_party/kepyur submodule update --init third_party/wifi-sdr
git -C third_party/kepyur/third_party/wifi-sdr submodule update --init external/devourer
```

#### 3. Generate MIPS16e2 On-Chip Streamer Headers (only if missing or updating `wifi-sdr`)

Pre-generated headers are already included in `generated/wsdr_fw/`. To regenerate them from `stream8822b.S` / `stream8822c.S` using Docker (or a local `mipsel-linux-gnu-as`):

```bash
./scripts/gen-mips-fw.sh
```

#### 4. Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R fpv_unit_tests --output-on-failure
```

#### 5. Package as a macOS `.app` Bundle (Optional)

Build a standalone `FPV Display.app` (with relocated `SDL3`/`libusb` dylibs and app icon) launchable from Finder or Spotlight:

```bash
./scripts/build-macos-app.sh
open "build/FPV Display.app"
```

### Usage

```bash
# List connected compatible USB adapters
./build/fpv-display --list-devices

# Select a specific adapter when multiple dongles are plugged in
./build/fpv-display --device 0
./build/fpv-display --bus 2 --port 2.2

# Launch (auto-scans analog VTXs on first run, or restores your last tuned channel)
./build/fpv-display

# Tune directly to a channel name or frequency (MHz)
./build/fpv-display --watch F3
./build/fpv-display --watch 5780

# Scan or watch HDZero
./build/fpv-display --scan both
./build/fpv-display --watch R1 --kind hdz

# Start fullscreen
./build/fpv-display --watch R4 --fullscreen

# USB 3 stability tuning (normally automatic; see docs/usb3-stability.md)
./build/fpv-display --watch F3 --unwedge-us 100 --usb-depth 768 --usb-timeout 200
```

#### Keyboard & Mouse Controls

The top toolbar (`SCAN` / `CH` / `REC` / `SHOT`), bottom detected-pilot chips, and 48-channel picker all support **mouse clicks**. Channel and picture preferences are saved automatically and restored on the next launch (pass `--reset-config` to ignore saved settings).

| Key | Action |
| :--- | :--- |
| `S` | Start / stop 5.8 GHz scan |
| `Space` / `T` | Toggle 48-channel visual picker |
| `↑` / `↓` | Previous / next channel (1–8) |
| `B` | Cycle band (`R` / `F` / `E` / `B` / `A` / `L`) |
| `1`–`9` | Tune directly to detected pilot #1–#9 |
| `M` | Toggle video system (Analog ⇔ HDZero) |
| `D` | Cycle antenna diversity (`Combine A+B` / `Best` / `Single A`) |
| `C` | Toggle 3-line adaptive comb filter (default: ON) |
| `I` | Toggle 5-direction ELA deinterlacing (default: ON) |
| `E` | Toggle analog sample rate (`40 MS/s BW40` ⇔ `20 MS/s BW20`) |
| `U` | Toggle adapter DC blind-spot repair (default: ON) |
| `G` / `+` / `-` | Toggle AUTO gain ⇔ adjust fixed gain (dB) |
| `L` | Toggle low-latency strip updates |
| `V` | Start / stop MP4 DVR recording (`~/Movies/FPV-Display/`, requires `ffmpeg`) |
| `P` | Save PNG screenshot (`~/Movies/FPV-Display/`) |
| `R` | Record 5 s of raw I/Q samples (`.cs16` + `.json`) |
| `F` | Toggle fullscreen |
| `H` / `Tab` | Toggle HUD overlay |
| `O` | Retry opening adapter (on connection error) |
| `Q` / `Esc` | Close picker or quit |

### Cross-Platform Support & CI

While focused on macOS, `fpv-display` also supports Linux (with udev rules and `rtw88_8822bu` blacklist) and Windows (Zadig WinUSB + MSYS2 MinGW64). See [docs/setup-platforms.md](docs/setup-platforms.md) for platform-specific instructions, and [docs/usb3-stability.md](docs/usb3-stability.md) for USB 3 buffer sizing, C2H RX-DMA unwedge recovery, and hub/connector troubleshooting.

### License

**GPL-2.0-only** ([LICENSE](LICENSE)), matching `gilankpam/kepyur`, `snokvist/wifi-sdr`, `OpenIPC/devourer`, and `Auburn/fpvDROID` (on-chip C2H unwedge recovery).

---

## 日本語

TP-Link Archer T3U Plus (RTL8822BU / RTL8812BU) などの Realtek 88x2 USB Wi-Fi アダプターを SDR 受信機として使い、5.8GHz FPV ドローンのカメラ映像（**アナログ NTSC/PAL カラー** および **HDZero**）を低遅延で表示するネイティブデスクトップアプリです。

[gilankpam/kepyur](https://github.com/gilankpam/kepyur)（DSP / Radio 層）および [snokvist/wifi-sdr](https://github.com/snokvist/wifi-sdr) / [OpenIPC/devourer](https://github.com/OpenIPC/devourer)（RTL8812BU 生 I/Q ストリーミング層）をベースに、SDL3（macOS では Metal バックエンド）によるネイティブ表示・HUD・マウス／キーボード操作・DVR 録画・スクリーンショット保存を備えています。

### 対応ハードウェア

- **TP-Link Archer T3U Plus** (`2357:0138`, RTL8822BU) — macOS 実機確認済み（USB 3 / 40 MS/s 連続 0 ドロップ）
- **TP-Link Archer T3U** (`2357:012d`) / **Archer T4U v3** (`2357:0115`) / 汎用 RTL8812BU (`0bda:b812`)
- **実験的対応（USB 2 のみ）**: RTL8812CU (`0bda:c812`) / RTL8812EU (`0bda:a81a`)
- ※ **USB 3.0 ポート**（変換ハブを使う場合も 5Gbps 対応）への接続が必要です。コールドプラグ直後に USB 2 で認識された場合でも、`fpv-display` 起動時に自動で USB 3 モードへ切り替えます（`--no-usb3-switch` で無効化可）。

### ビルド方法 (macOS)

#### 1. 依存パッケージ（Homebrew）

```bash
brew install cmake pkg-config libusb sdl3 ffmpeg
```
（※ `ffmpeg` は MP4 DVR 録画を使う場合のみ必要です）

#### 2. サブモジュール取得

```bash
git submodule update --init third_party/kepyur
git -C third_party/kepyur submodule update --init third_party/wifi-sdr
git -C third_party/kepyur/third_party/wifi-sdr submodule update --init external/devourer
```

#### 3. MIPS16e2 オンチップストリーマヘッダの生成（通常は不要／更新時のみ）

事前生成済みのヘッダは `generated/wsdr_fw/` に同梱されています。再生成が必要な場合のみ、Docker（またはローカルの `mipsel-linux-gnu-as`）で実行します：

```bash
./scripts/gen-mips-fw.sh
```

#### 4. ビルド

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build -R fpv_unit_tests --output-on-failure
```

#### 5. macOS `.app` バンドル化（任意）

Finder や Spotlight からダブルクリック起動できる自己完結型 `.app`（`SDL3` / `libusb` 同梱・アイコン付き）を作成できます：

```bash
./scripts/build-macos-app.sh
open "build/FPV Display.app"
```

### 使い方

```bash
# 接続中の対応 USB アダプターを一覧表示
./build/fpv-display --list-devices

# 複数アダプター接続時に特定のアダプターを指定して起動
./build/fpv-display --device 0
./build/fpv-display --bus 2 --port 2.2

# 自動スキャンして検出されたアナログ VTX を表示（初回起動時／前回 CH がある場合は自動復元）
./build/fpv-display

# チャンネル名または周波数（MHz）を直接指定して表示
./build/fpv-display --watch F3
./build/fpv-display --watch 5780

# HDZero をスキャン／表示
./build/fpv-display --scan both
./build/fpv-display --watch R1 --kind hdz

# フルスクリーン起動（3ライン・コムフィルタ／ELA はデフォルト ON）
./build/fpv-display --watch R4 --fullscreen
```

#### キーボード・マウス操作

上部ツールバー（`SCAN` / `CH` / `REC` / `SHOT`）および下部パイロット一覧・48ch チャンネルピッカーは**マウスクリック操作**に対応しています。また、チャンネル・画質設定は自動保存され、次回起動時に復元されます（`--reset-config` で無視）。

| キー | 動作 |
| :--- | :--- |
| `S` | 5.8GHz スキャン開始 / 途中停止 |
| `Space` / `T` | 48ch チャンネルピッカー開閉（マウスで任意のバンド/CH へ選局） |
| `↑` / `↓` | チャンネル切替（1〜8） |
| `B` | バンド切替（R / F / E / B / A / L） |
| `1`〜`9` | スキャン検出済みパイロットへ直接選局 |
| `M` | 方式切替（Analog ⇔ HDZero） |
| `D` | アンテナダイバーシティ切替（Combine A+B / Best / Single A） |
| `C` | アナログ 3ライン・コムフィルタ ON/OFF（既定 ON） |
| `I` | 5方向エッジ適応デインターレース (ELA) ON/OFF（既定 ON） |
| `E` | アナログ受信レート切替（40 MS/s BW40 ⇔ 20 MS/s BW20） |
| `U` | DC フィルタ補正（Blind-spot repair）ON/OFF |
| `G` / `+` / `-` | ゲイン切替（AUTO ⇔ 固定 dB 調整） |
| `L` | 低遅延ストリップ描画 ON/OFF |
| `V` | DVR 動画録画 (MP4) 開始 / 停止（`~/Movies/FPV-Display/` へ保存、要 `ffmpeg`） |
| `P` | スクリーンショット (PNG) 保存（`~/Movies/FPV-Display/` へ保存） |
| `R` | 5秒間の生 I/Q 録画（`.cs16` + `.json`） |
| `F` | フルスクリーン切替 |
| `H` / `Tab` | HUD オーバーレイ表示 ON/OFF |
| `O` | アダプタ再オープン（接続エラー時） |
| `Q` / `Esc` | ピッカーを閉じる / 終了 |

### マルチプラットフォーム対応 & CI / USB 3 安定化メモ

- macOS を主眼としつつ、Linux（udev ルール + `rtw88_8822bu` ブラックリスト）および Windows（Zadig WinUSB + MSYS2 MinGW64）でのビルドにも対応しています。詳細は [docs/setup-platforms.md](docs/setup-platforms.md) を参照してください。
- USB 3 バッファ深度（`--usb-depth`）・タイムアウト（`--usb-timeout`）・チップ内 C2H RX-DMA 復帰（`--unwedge-us`）・ハブやコネクタ接触起因のドロップ対処については [docs/usb3-stability.md](docs/usb3-stability.md) にまとめています。

### ライセンス

**GPL-2.0-only**（[LICENSE](LICENSE)）— `gilankpam/kepyur`、`snokvist/wifi-sdr`、`OpenIPC/devourer`、および `Auburn/fpvDROID`（チップ内 C2H 復帰処理）に準拠します。
