# USB 3 Streaming Stability & Buffer Tuning Notes (RTL8822BU / macOS)

このドキュメントは、TP-Link Archer T3U Plus (RTL8822BU) を macOS（Mac mini / MacBook Air 等）で USB 3 連続ストリーミング（40 MS/s・20 MS/s）する際の **USB バッファリング・タイムアウト・C2H RX-DMA ストール復帰・物理接続** に関する解析と設計メモです。

---

## 1. USB Bulk-IN バッファキュー深度（`--usb-depth`）とタイムアウト（`--usb-timeout`）

### キュー深度（デフォルト: `768`）
- RTL8822BU は 1 バンク（64 KiB = 8,192 サンプル）を **データパケット 4 本（各 16,376 B）＋トレーラー 1 本（192 B）＝計 5 回の Bulk-IN 転送** として送出します。
- 各転送バッファは 16 KiB のため、キュー深度と先読みバッファ容量・時間余裕は以下の通りです（40 MS/s では 1 バンク = 204.8 µs、20 MS/s では 409.6 µs）：

| `--usb-depth` | 確保メモリ | 40 MS/s 時のバッファ時間 | 20 MS/s 時のバッファ時間 |
| ---: | ---: | ---: | ---: |
| `128` | 2 MiB | ~5.2 ms | ~10.5 ms |
| `256` | 4 MiB | ~10.5 ms | ~21.0 ms |
| `768`（デフォルト） | 12 MiB | **~31.5 ms** | **~62.9 ms** |
| `1024`（上限） | 16 MiB | ~41.9 ms | ~83.9 ms |

### なぜ `depth` や `timeout` を縮めてはいけないか（実機検証メモ）
- 一部の USB 3 ホストで C2H ストールが起きた際、回復時間を短くする目的で `--usb-depth 128` / `256` や `--usb-timeout 30` / `50`（ms）を実機検証しました。
- しかしキューを浅く・タイムアウトを短くすると、ハブ経由の一時的な USB 揺らぎで **誤タイムアウトによる不要な再起動** や **一時的なバッファ枯渇** が起き、かえって映像同期が一瞬乱れるちらつきが発生しました。
- そのため、デフォルトは **`--usb-depth 768` / `--usb-timeout 200`（ms）** に維持しています（調整用 CLI オプションとして残しています）。

---

## 2. 40 MS/s → 20 MS/s 自動フォールバック（`--allow-fallback`）

- 上流の `kepyur` は 5 秒間に 3 回ストリームが再起動すると自動的に 40 MS/s から 20 MS/s へ落とします。
- ただし RTL8822BU の C2H ストールは **バンク間の空き時間が長い 20 MS/s の方が発生頻度が上がる** 傾向があり、また 20 MS/s では受信フィルタ帯域も BW40（±17 MHz）から BW20（±10 MHz）へ狭くなります。
- そのため `fpv-display` ではデフォルトで自動フォールバックを **無効** にし、40 MS/s を維持します。ホスト帯域が本当に不足する環境で自動フォールバックを使いたい場合は `--allow-fallback` を指定してください。

---

## 3. RTL8822BU C2H RX-DMA ストール（C2H wedge）とチップ内復帰（`--unwedge-us`）

### 症状と原因
- ホスト側 CPU・キューに十分な余裕がある状態（`dropped usb 0`, `usb gaps 0/0/0`）にもかかわらず、特定の USB 3 xHCI コントローラやハブの組み合わせでチップ側の C2H エンジンが停止し、レジスタ `0x0294` の BIT16（リクエスト保留中）が立ったまま戻らなくなる現象です（[wifi-sdr FINDINGS.md](../third_party/kepyur/third_party/wifi-sdr/FINDINGS.md) / [Auburn/fpvDROID](https://github.com/Auburn/fpvDROID)）。
- 従来はホスト側の `200 ms` タイムアウト待ち → ストリーム全体再起動となるため、数百 ms のフリーズが発生していました。

### 実装した対策（Auburn/fpvDROID より移植、GPL-2.0-only）
1. **チップ内蔵 MIPS16e2 ファームウェアでの即時復帰パルス**（[src/fw/stream8822b.S](../src/fw/stream8822b.S)）
   - `SEND` マクロ内で `0x0294` BIT16 の保留時間を監視し、`unwedge_us`（デフォルト `100 us`）を超えるとチップ自身が `REG_CR (0x0100)` の `HCI_RXDMA_EN` / `RXDMA_EN`（bit 1 & 3）を約 10 µs オフ→オンして C2H エンジンをその場で解放します。
   - 各データパケット送出時刻（`taken5[0..3]`）とパルス回数（`pulses`）もトレーラー（40 B `TrailerStamps`）に記録します。
2. **ホスト側パケット再結合とパート別デッドライン判定**（[src/wsdr_unwedge/bank_assembler.h](../src/wsdr_unwedge/bank_assembler.h), [bank_assembler.cpp](../src/wsdr_unwedge/bank_assembler.cpp), [stream88xx.cpp](../src/wsdr_unwedge/stream88xx.cpp)）
   - パルスで解放されたパケット（先頭 `K` バイト重複の `16384 B` ＋残り `K - 8 B` 転送）を `BankAssembler` が再結合し、バンク欠損・再起動なしで復旧します。
   - 途中切断パケット・重複パケット・異常タイムスタンプもストリーム全体を再起動せず 1 バンク単位で処理し、`taken5` によりパート単位のデッドライン判定を行います。
3. **プロセス内自動有効化（`--unwedge-us auto`）**
   - 正常なホスト（例: Mac mini や安定したハブ）では初期値 `0`（オーバーヘッドなし）のまま動作します。
   - 1 回でも C2H ストール（`0x0294` BIT16 固着）を検知すると、ホスト側で `REG_CR (0x0100)` bit 1 & 3 の復帰パルスを行い、同一プロセス内の以降のランで自動的にチップ内復帰（`100 us`）を有効化します。
   - CLI の `--unwedge-us 100` または環境変数 `WSDR_WEDGE_US=100` で起動直後から有効化、`--unwedge-us 0` で無効化できます。
   - ※ `unwedge_us` を `300 us` などに大きくしすぎると ADC の次周回と重なりパケット再結合率が下がり 1 回のストールで複数バンク欠損するため、通常は `100 us` 付近が最適です。

---

## 4. USB 3 省電力（LPM）無効化と Cut-D PHY 調整

[src/wsdr_unwedge/stream88xx.cpp](../src/wsdr_unwedge/stream88xx.cpp) の `tune_usb3_link()` で USB 3 ストリーム開始前に以下を自動適用します：
1. **USB 3.0 U1 / U2 LPM の無効化**：デバイスへ標準 `CLEAR_FEATURE`（`U1_ENABLE=48`, `U2_ENABLE=49`）を送信し、バンク間の短い隙間での省電力遷移を抑止。
2. **RTL8822B Cut-D（`cut=3`）USB 3 PHY イコライザ設定**：Linux `rtw88`（`usb3_param_8822b`）と同様に、USB 3 PHY レジスタ `0x01` へ `0xA841`（`0xFF0C..0xFF0E` 経由）を適用。

---

## 5. トラブルシューティング（物理接続・ハブ）

`-v` ログに以下のような **1024 バイトの倍数でない途中切断パケット** や頻繁な `dropped banks` が出る場合：

```text
stream: stray bank 1697 part 0 len 5717: e0 3f 00 80 ...
[kepyur I] status: ... restarts 0, dropped banks 132 ...
```

- ノート PC（MacBook Air 等）の USB-C ポートとハブ／アダプタ間の **物理的なコネクタ接触抵抗や USB 3 信号品質・給電不足** が原因で SuperSpeed リンクエラーが頻発している可能性があります（実際に Mac mini で問題なかった同一ハブでも、MacBook Air の USB-C コネクタとの接触相性だけで毎秒 20+ バンク欠損が発生し、**別の USB 3 ハブへ交換しただけで `dropped banks 0` へ改善** した実測例があります）。
- 対処の目安：
  1. 別の USB-C ポート、または別の USB 3.0（5Gbps）対応ハブ／変換ケーブルを試す。
  2. ノート PC の場合は AC 給電接続時・セルフパワーハブでの挙動を確認する。
  3. どうしても相性の悪いホストで使う場合は `--unwedge-us 100` を指定すると、ストールによる 200 ms フリーズを抑えられます。

---

## 6. macOS での USB 2 → USB 3 切替時の起動フリーズ対策（v1.0.1）

- アダプターを挿し直した直後は USB 2 で認識されるため、起動時に `NO_PDN_CHIPOFF`（`0xc4 |= BIT17`）を書き込んで USB 3 へ再列挙させます。
- macOS の Darwin `libusb`（IOKit）では、この即時切断が同期 `libusb_control_transfer()` や直後の `libusb_release_interface()` / `libusb_close()` / `libusb_exit()` と競合して無限待機することがありました。
- [src/usb_devices.cpp](../src/usb_devices.cpp) で `NO_PDN_CHIPOFF` 送信を非同期＋上限 300 ms 化し、切断後の `libusb_release_interface()` 省略と 2.5 秒ウォッチドッグ（＋[src/main.cpp](../src/main.cpp) 側のキャンセル可能な終了処理）を入れることで解消しています。
