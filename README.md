# FPV Display (macOS / Native SDL3)

TP-Link Archer T3U Plus (RTL8822BU / RTL8812BU) などの Realtek 88x2 USB Wi-Fi アダプターを SDR 受信機として使い、5.8GHz FPV ドローンのカメラ映像（**アナログ NTSC/PAL カラー** および **HDZero**）を低遅延で表示するネイティブデスクトップアプリです。

[gilankpam/kepyur](https://github.com/gilankpam/kepyur)（DSP / Radio 層）および [snokvist/wifi-sdr](https://github.com/snokvist/wifi-sdr) / [OpenIPC/devourer](https://github.com/OpenIPC/devourer)（RTL8812BU 生 I/Q ストリーミング層）をベースに、SDL3（macOS では Metal バックエンド）によるネイティブ表示・HUD・キーボード操作を備えています。

## 対応ハードウェア

- **TP-Link Archer T3U Plus** (`2357:0138`, RTL8822BU) — macOS 実機確認済み（USB 3 / 40 MS/s 連続 0 ドロップ）
- **TP-Link Archer T3U** (`2357:012d`) / **Archer T4U v3** (`2357:0115`) / 汎用 RTL8812BU (`0bda:b812`)
- ※ **USB 3.0 ポート**（変換ハブを使う場合も 5Gbps 対応）への接続が必要です。コールドプラグ直後に USB 2 で認識された場合でも、`fpv-display` 起動時に自動で USB 3 モードへ切り替えます（`--no-usb3-switch` で無効化可）。

## ビルド方法 (macOS)

### 1. 依存パッケージ（Homebrew）

```bash
brew install cmake pkg-config libusb sdl3
```

### 2. サブモジュール取得

```bash
git submodule update --init third_party/kepyur
git -C third_party/kepyur submodule update --init third_party/wifi-sdr
git -C third_party/kepyur/third_party/wifi-sdr submodule update --init external/devourer
```

### 3. MIPS16e2 オンチップストリーマヘッダの生成（初回のみ）

`generated/wsdr_fw/stream8822b.h` と `stream8822c.h` が未生成の場合、Docker（またはローカルの `mipsel-linux-gnu-as`）で一度だけ生成します：

```bash
./scripts/gen-mips-fw.sh
```

### 4. ビルド

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

### 5. macOS `.app` バンドル化（任意）

Finder や Spotlight からダブルクリック起動できる自己完結型 `.app`（`SDL3` / `libusb` 同梱・アイコン付き）を作成できます：

```bash
./scripts/build-macos-app.sh
open "build/FPV Display.app"
```

## 使い方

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

# フルスクリーン起動（3ライン・コムフィルタはデフォルト ON）
./build/fpv-display --watch R4 --fullscreen
```

### キーボード・マウス操作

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
| `Q` / `Esc` | 終了 |

## マルチプラットフォーム対応 & CI

macOS を主眼としつつ、Linux（udev ルール + `rtw88_8822bu` ブラックリスト）および Windows（Zadig WinUSB + MSYS2 MinGW64）でのビルドにも対応しています。詳細は [docs/setup-platforms.md](docs/setup-platforms.md) を参照してください。

## ライセンス

**GPL-2.0-only**（[LICENSE](LICENSE)）— `gilankpam/kepyur`、`snokvist/wifi-sdr`、`OpenIPC/devourer` に準拠します。
