// SPDX-License-Identifier: GPL-2.0-only
// Unit tests for channel parsing and Radio::status_json() parser (no hardware required).
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "bank_assembler.h"
#include "channels.h"
#include "config.h"
#include "dropout_conceal.h"
#include "picture_hooks.h"
#include "recorder.h"
#include "status_parse.h"
#include "usb_devices.h"

static void test_channels() {
  double mhz = 0;
  fpv::ChannelRef ref;

  assert(fpv::parse_channel_or_mhz("R4", mhz, &ref));
  assert(std::fabs(mhz - 5769.0) < 1e-6);
  assert(ref.name() == "R4");

  assert(fpv::parse_channel_or_mhz("f3", mhz, &ref));
  assert(std::fabs(mhz - 5780.0) < 1e-6);
  assert(ref.name() == "F3");

  assert(fpv::parse_channel_or_mhz("L1", mhz, &ref));
  assert(std::fabs(mhz - 5362.0) < 1e-6);
  assert(ref.name() == "L1");

  assert(fpv::parse_channel_or_mhz("5820", mhz, &ref));
  assert(std::fabs(mhz - 5820.0) < 1e-6);
  assert(ref.name() == "F5");

  assert(!fpv::parse_channel_or_mhz("", mhz));
  assert(!fpv::parse_channel_or_mhz("Z9", mhz));
  assert(!fpv::parse_channel_or_mhz("2400", mhz));
  assert(!fpv::parse_channel_or_mhz("abc", mhz));
}

static void test_status_parse_analog() {
  const std::string json =
      R"({"open":true,"usb3":true,"chip":"RTL8822B","rx_state":"streaming","rx_error":"","last_fault":"",)"
      R"("mode":"watch","freq_hz":5780000000,"watch_hz":5780000000,"watch_kind":"analog","fs":20000000,)"
      R"("banks":1234,"dropped":0,"decode_dropped":0,"restarts":0,"reopens":0,"usb_unstable":false,)"
      R"("dsp_load":0.15,"antennas":2,"gain_db":15,"gain_auto":true,"watch_msps":20,"fallback":false,)"
      R"("watch":{"kind":"analog","mhz":5780,"name":"F3","locked":true,"fps":59.9,"bars":4,"antennas":2,)"
      R"("latency_ms":9.4,"load":0.22,"dropped":2,"usb":"ok"},)"
      R"("decode_load":0.22,"ant_snr_db":[14.2,11.8],"snr_db":28.5,)"
      R"("video":{"locked":true,"holding":false,"filter_mhz":0,"lock":0.97,"std":"NTSC","fps":59.9,)"
      R"("acquisitions":1,"losses":0,"rephases":0,"colour":true},"test":null,"pilots":[]})";

  const fpv::RadioStatus st = fpv::parse_radio_status(json);
  assert(st.open);
  assert(st.usb3);
  assert(st.chip == "RTL8822B");
  assert(st.mode == "watch");
  assert(st.watch_kind == "analog");
  assert(st.watch_name == "F3");
  assert(st.watch_locked);
  assert(st.watch_bars == 4);
  assert(std::fabs(st.watch_fps - 59.9) < 0.01);
  assert(std::fabs(st.watch_latency_ms - 9.4) < 0.01);
  assert(st.watch_dropped == 2);
  assert(st.gain_auto);
  assert(std::fabs(st.gain_db - 15.0) < 0.01);
  assert(st.have_ant_snr);
  assert(std::fabs(st.ant_snr_a - 14.2) < 0.01);
  assert(std::fabs(st.ant_snr_b - 11.8) < 0.01);
  assert(st.std_name == "NTSC");
  assert(st.colour);
  assert(!st.holding);
}

static void test_status_parse_hdz_and_scan() {
  const std::string json =
      R"({"open":true,"usb3":true,"chip":"RTL8822B","mode":"scan","scan_step":5,"scan_steps":20,)"
      R"("watch_kind":"hdzero","hdz_format":"720p60","hdz_decoded":true,"aspect":"16:9","ant_active":1})";
  const fpv::RadioStatus st = fpv::parse_radio_status(json);
  assert(st.mode == "scan");
  assert(st.scan_step == 5);
  assert(st.scan_steps == 20);
  assert(st.watch_kind == "hdzero");
  assert(st.hdz_format == "720p60");
  assert(st.aspect == "16:9");
  assert(st.ant_active == 1);
}

static void test_png_and_dvr() {
  namespace fs = std::filesystem;
  const fs::path tmp_dir = fs::temp_directory_path() / "fpv_display_unit_tests";
  std::error_code ec;
  fs::create_directories(tmp_dir, ec);

  // 1. PNG screenshot roundtrip header check
  const int w = 64, h = 48;
  std::vector<uint8_t> rgba(static_cast<size_t>(w) * h * 4, 0xff);
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const size_t i = (static_cast<size_t>(y) * w + x) * 4;
      rgba[i + 0] = static_cast<uint8_t>(x * 4);
      rgba[i + 1] = static_cast<uint8_t>(y * 5);
      rgba[i + 2] = 128;
      rgba[i + 3] = 255;
    }
  }
  const fs::path png_path = tmp_dir / "test_shot.png";
  std::string err;
  assert(fpv::save_png_rgba(png_path.string(), rgba.data(), w, h, &err));
  assert(fs::exists(png_path));
  assert(fs::file_size(png_path) > 64);
  {
    std::ifstream in(png_path, std::ios::binary);
    uint8_t sig[8] = {};
    in.read(reinterpret_cast<char *>(sig), 8);
    assert(sig[0] == 137 && sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G');
  }

  // 2. DVR MP4 recording (if ffmpeg is installed on this machine)
  if (!fpv::find_ffmpeg().empty()) {
    const fs::path mp4_path = tmp_dir / "test_dvr.mp4";
    fpv::DvrRecorder rec;
    assert(rec.start(mp4_path.string(), w, h, 30, "4:3", &err));
    for (int f = 0; f < 10; f++) {
      rgba[0] = static_cast<uint8_t>(f * 20);
      rec.push_frame(rgba.data(), w, h);
    }
    rec.stop();
    assert(rec.last_error().empty());
    assert(fs::exists(mp4_path));
    assert(fs::file_size(mp4_path) > 256);
  }

  fs::remove_all(tmp_dir, ec);
}

static void test_user_config() {
  namespace fs = std::filesystem;
  const fs::path cfg_path = fs::temp_directory_path() / "fpv_display_unit_tests_cfg" / "config.ini";
  std::error_code ec;
  fs::remove_all(cfg_path.parent_path(), ec);

  fpv::UserConfig w;
  w.has_last_channel = true;
  w.last_mhz = 5780.0;
  w.last_kind = "hdzero";
  w.diversity = "best";
  w.comb = false;
  w.smooth_lines = true;
  w.undc = false;
  w.strips = true;
  w.rate_msps = 20;
  w.gain_auto = false;
  w.gain_db = 12.0;
  w.hud_visible = false;
  assert(fpv::save_user_config(cfg_path.string(), w));

  fpv::UserConfig r;
  assert(fpv::load_user_config(cfg_path.string(), r));
  assert(r.has_last_channel);
  assert(std::fabs(r.last_mhz - 5780.0) < 1e-6);
  assert(r.last_kind == "hdzero");
  assert(r.diversity == "best");
  assert(r.comb == false);
  assert(r.smooth_lines == true);
  assert(r.undc == false);
  assert(r.strips == true);
  assert(r.rate_msps == 20);
  assert(r.gain_auto == false);
  assert(std::fabs(r.gain_db - 12.0) < 1e-6);
  assert(r.hud_visible == false);

  fs::remove_all(cfg_path.parent_path(), ec);
}

static void test_usb_adapter_formatting() {
  assert(fpv::known_adapter_model(0x2357, 0x0138, 0xb812) == "TP-Link Archer T3U Plus");
  assert(fpv::known_adapter_model(0x2357, 0x0115, 0xb812) == "TP-Link Archer T4U v3");
  assert(fpv::known_adapter_model(0x0bda, 0xb812, 0xb812) == "Realtek RTL8812BU Generic");
  fpv::UsbAdapterInfo info;
  info.index = 0;
  info.vid = 0x2357;
  info.pid = 0x0138;
  info.rtl_pid = 0xb812;
  info.bus = 2;
  info.port = "2.2";
  info.superspeed = true;
  info.chip_name = "RTL8822BU (8812BU)";
  info.model_name = "TP-Link Archer T3U Plus";
  info.continuous_video_capable = true;
  const std::string line = fpv::format_usb_adapter(info);
  assert(line.find("TP-Link Archer T3U Plus") != std::string::npos);
  assert(line.find("2357:0138") != std::string::npos);
  assert(line.find("USB 3 SuperSpeed") != std::string::npos);
}

static std::vector<uint8_t> make_data_pkt(uint8_t seed_byte) {
  std::vector<uint8_t> pkt(24 + wsdr::Stream8822b::kChunk);
  wsdr::BankAssembler::make_desc(pkt.data(), wsdr::Stream8822b::kChunk);
  for (size_t i = 0; i < wsdr::Stream8822b::kChunk; i++) {
    pkt[24 + i] = static_cast<uint8_t>(seed_byte + (i & 0x7f));
  }
  return pkt;
}

static std::vector<uint8_t> make_trailer_pkt(uint32_t seq, uint32_t target5, uint32_t start5,
                                             const uint32_t taken5[4], uint32_t end5, uint32_t pulses = 0,
                                             uint32_t skipped = 0, uint8_t prefix_fill = 0x42) {
  std::vector<uint8_t> pkt(24 + wsdr::Stream8822b::kTrailerPayload, 0);
  wsdr::BankAssembler::make_desc(pkt.data(), wsdr::Stream8822b::kTrailerPayload);
  std::memset(pkt.data() + 24, prefix_fill, wsdr::Stream8822b::kPrefix);
  wsdr::TrailerStamps ts{};
  ts.seq = seq;
  ts.target5 = target5;
  ts.start5 = start5;
  ts.end5 = end5;
  ts.reserved[0] = pulses;
  for (int k = 0; k < 4; k++) ts.reserved[1 + k] = taken5[k];
  ts.skipped = skipped;
  std::memcpy(pkt.data() + 24 + wsdr::Stream8822b::kPrefix, &ts, sizeof ts);
  return pkt;
}

static void test_bank_assembler_unwedge_and_recovery() {
  // 1. Auto-arming unwedge hook behavior.
  fpv_set_usb_unwedge_us(-1);
  assert(fpv_effective_unwedge_us(false) == 0);
  fpv_set_usb_unwedge_us(100);
  assert(fpv_effective_unwedge_us(true) == 100);
  assert(fpv_effective_unwedge_us(false) == 0);
  fpv_set_usb_unwedge_us(0);
  assert(fpv_effective_unwedge_us(true) == 0);
  fpv_set_usb_unwedge_us(-1);

  // 2. Normal 40 MS/s bank + freed wedged packet at K=8192 and K=6144 with per-part deadline check.
  wsdr::StreamCfg cfg;
  cfg.la.rate_sel = 1;  // 40 MS/s: period5 = 1024 (204.8 us)
  cfg.guard_us = 4;     // guard5 = 20
  cfg.drop_late = true;
  uint32_t drop_cb_count = 0;
  cfg.on_drop = [&](uint32_t, const std::string &) { drop_cb_count++; };

  wsdr::StreamStats st;
  wsdr::BankAssembler as(cfg, st);
  const uint32_t period5 = 1024;

  // Helper to feed a clean bank at seq.
  auto feed_clean_bank = [&](uint32_t seq, uint32_t pulses = 0, uint32_t skipped = 0) {
    const uint32_t due = 100000 + seq * period5;
    for (int k = 0; k < 4; k++) {
      auto p = make_data_pkt(static_cast<uint8_t>(seq * 7 + k));
      assert(!as.feed(p.data(), static_cast<int>(p.size())));
    }
    const uint32_t taken[4] = {due + 215, due + 430, due + 645, due + 860};
    auto trl = make_trailer_pkt(seq, due, due + 5, taken, due + 870, pulses, skipped);
    assert(as.feed(trl.data(), static_cast<int>(trl.size())));
    assert(as.info().seq == seq);
  };

  // Warm up past grace window (banks 0..4).
  for (uint32_t s = 0; s < 5; s++) feed_clean_bank(s);
  assert(st.banks == 5);
  assert(st.drops == 0);

  // Bank 5: simulate an on-chip C2H unwedge pulse on part 0 (K = 8192):
  // transfer 1 = 16384 bytes (first 8192 bytes of packet 0, then packet 0 starts again at offset 8192)
  // transfer 2 = 8184 bytes (remainder of packet 0)
  // Bank finishes at 280 us after due (1400 fifths), which is > 200.8 us whole-bank budget
  // but EVERY part started ahead of adc_back5 - 20 us, so it MUST pass whole with 0 drops!
  {
    const uint32_t seq = 5;
    const uint32_t due = 100000 + seq * period5;
    auto p0 = make_data_pkt(0x50);
    std::vector<uint8_t> t1(16384);
    std::memcpy(t1.data(), p0.data(), 8192);
    std::memcpy(t1.data() + 8192, p0.data(), 8192);
    std::vector<uint8_t> t2(8192 - 8);
    std::memcpy(t2.data(), p0.data() + 8192, 8192 - 8);

    assert(!as.feed(t1.data(), static_cast<int>(t1.size())));
    assert(as.holding());
    assert(!as.feed(t2.data(), static_cast<int>(t2.size())));
    assert(!as.holding());
    assert(as.mended() == 1);

    for (int k = 1; k < 4; k++) {
      auto pk = make_data_pkt(static_cast<uint8_t>(0x50 + k));
      assert(!as.feed(pk.data(), static_cast<int>(pk.size())));
    }
    // Part 0 took ~155 us (775 fifths) due to 100 us unwedge pulse + 10 us pulse + 45 us resend.
    // Parts 1, 2, 3 start at 155, 198, 241 us; end at 284 us (1420 fifths).
    const uint32_t taken[4] = {due + 775, due + 990, due + 1205, due + 1420};
    auto trl = make_trailer_pkt(seq, due, due + 5, taken, due + 1425, /*pulses=*/1, /*skipped=*/0);
    assert(as.feed(trl.data(), static_cast<int>(trl.size())));
    assert(as.info().seq == 5);
    assert(as.rx_pulses() == 1);
    assert(st.drops == 0);
    // Verify reassembled payload matches p0 byte-for-byte.
    assert(std::memcmp(as.bank() + wsdr::BankAssembler::chunk_off(0), p0.data() + 24,
                       wsdr::Stream8822b::kChunk) == 0);
  }

  // Bank 6 skipped by on-chip skip5, bank 7 arrives whole with skipped=1 -> 1 drop, bank 7 delivered whole!
  feed_clean_bank(7, /*pulses=*/1, /*skipped=*/1);
  assert(st.skipped == 1);
  assert(st.drops == 1);
  assert(drop_cb_count == 1);

  // Bank 8: duplicate data packet after part 1 -> skipped as stray, bank still whole!
  {
    const uint32_t seq = 8;
    const uint32_t due = 100000 + seq * period5;
    auto p0 = make_data_pkt(0x80);
    auto p1 = make_data_pkt(0x81);
    auto p2 = make_data_pkt(0x82);
    auto p3 = make_data_pkt(0x83);
    assert(!as.feed(p0.data(), static_cast<int>(p0.size())));
    assert(!as.feed(p1.data(), static_cast<int>(p1.size())));
    assert(!as.feed(p1.data(), static_cast<int>(p1.size())));  // duplicate of part 1!
    assert(as.duplicates() == 1);
    assert(!as.feed(p2.data(), static_cast<int>(p2.size())));
    assert(!as.feed(p3.data(), static_cast<int>(p3.size())));
    const uint32_t taken[4] = {due + 215, due + 430, due + 645, due + 860};
    auto trl = make_trailer_pkt(seq, due, due + 5, taken, due + 870, 1, 1);
    assert(as.feed(trl.data(), static_cast<int>(trl.size())));
    assert(as.info().seq == 8);
  }

  // Bank 9: cut-short packet (K = 15360 with non-matching start) -> bank 9 dropped cleanly, bank 10 whole!
  {
    const uint32_t seq = 9;
    const uint32_t due = 100000 + seq * period5;
    auto p0 = make_data_pkt(0x90);
    auto p1 = make_data_pkt(0x91);
    std::vector<uint8_t> t1(16384);
    std::memcpy(t1.data(), p0.data(), 15360);
    std::memcpy(t1.data() + 15360, p1.data(), 1024);
    std::vector<uint8_t> t2(15360 - 8);
    std::memcpy(t2.data(), p1.data() + 1024, 15360 - 8);
    assert(!as.feed(t1.data(), static_cast<int>(t1.size())));
    assert(!as.feed(t2.data(), static_cast<int>(t2.size())));
    assert(as.cut() == 1);
    auto p2 = make_data_pkt(0x92);
    auto p3 = make_data_pkt(0x93);
    assert(!as.feed(p2.data(), static_cast<int>(p2.size())));
    assert(!as.feed(p3.data(), static_cast<int>(p3.size())));
    const uint32_t taken[4] = {due + 215, due + 430, due + 645, due + 860};
    auto trl = make_trailer_pkt(seq, due, due + 5, taken, due + 870, 1, 1);
    assert(!as.feed(trl.data(), static_cast<int>(trl.size())));  // bank 9 dropped, no exception!
  }
  feed_clean_bank(10, 1, 1);
  assert(as.info().seq == 10);

  // Bank 11: bogus trailer stamp (way off due time) -> dropped cleanly, bank 12 whole!
  {
    const uint32_t seq = 11;
    const uint32_t due = 100000 + seq * period5;
    for (int k = 0; k < 4; k++) {
      auto pk = make_data_pkt(static_cast<uint8_t>(0xb0 + k));
      assert(!as.feed(pk.data(), static_cast<int>(pk.size())));
    }
    const uint32_t taken[4] = {due + 215, due + 0x70000000u, due + 645, due + 860};
    auto trl = make_trailer_pkt(seq, due, due + 5, taken, due + 870, 1, 1);
    assert(!as.feed(trl.data(), static_cast<int>(trl.size())));
    assert(as.bogus_stamps() == 1);
  }
  feed_clean_bank(12, 1, 1);
  assert(as.info().seq == 12);

  // Bank 13: trailer appended after 2048 bytes (tail) -> bank 13 dropped, seq stays in step for bank 14!
  {
    const uint32_t seq = 13;
    const uint32_t due = 100000 + seq * period5;
    for (int k = 0; k < 3; k++) {
      auto pk = make_data_pkt(static_cast<uint8_t>(0xd0 + k));
      assert(!as.feed(pk.data(), static_cast<int>(pk.size())));
    }
    const uint32_t taken[4] = {due + 215, due + 430, due + 645, due + 860};
    auto trl = make_trailer_pkt(seq, due, due + 5, taken, due + 870, 1, 1);
    std::vector<uint8_t> combined(2048 + trl.size(), 0x11);
    std::memcpy(combined.data() + 2048, trl.data(), trl.size());
    assert(!as.feed(combined.data(), static_cast<int>(combined.size())));
  }
  feed_clean_bank(14, 1, 1);
  assert(as.info().seq == 14);

  // Bank 15: truly late part 1 (started past adc_back5 - 20 us) -> dropped cleanly, bank 16 whole!
  {
    const uint32_t seq = 15;
    const uint32_t due = 100000 + seq * period5;
    for (int k = 0; k < 4; k++) {
      auto pk = make_data_pkt(static_cast<uint8_t>(0xf0 + k));
      assert(!as.feed(pk.data(), static_cast<int>(pk.size())));
    }
    // adc_back5(chunk_off(1) - 24) - 100 = 1024 - 20 + 257 - 100 = 1161 fifths (~232 us).
    // Starting part 1 at 1300 fifths (260 us) is genuinely overrun and must be dropped.
    const uint32_t taken[4] = {due + 1300, due + 1500, due + 1700, due + 1900};
    auto trl = make_trailer_pkt(seq, due, due + 5, taken, due + 1905, 1, 1);
    assert(!as.feed(trl.data(), static_cast<int>(trl.size())));
  }
  feed_clean_bank(16, 1, 1);
  assert(as.info().seq == 16);
}

static void test_dropout_concealer() {
  std::vector<uint8_t> zeros(65536, 0);
  assert(fpv::DropoutConcealer::is_zero_bank(zeros));
  std::vector<uint8_t> live(65536, 0);
  live[32768] = 0x5a;
  assert(!fpv::DropoutConcealer::is_zero_bank(live));

  // Build a synthetic locked NTSC FrontEnd to verify even-line-delay concealment.
  kp::FrontEnd fe(40e6, 0.0, [](const kp::Frame &) {});
  fpv::DropoutConcealer dc;
  dc.sync_stream(&fe, 1);
  // While acquiring, concealment must refuse to activate.
  std::vector<float> out;
  assert(!dc.try_conceal(fe.stats(), fe.fs_demod(), 40e6, 65536, out));
  // Feed clean synthetic NTSC sync pulses (~70 ms at 20 MS/s) so decoder acquires.
  const double fs = 20e6;
  const double T = 63.5556e-6 * fs;  // ~1271.11 samples
  const int hs = static_cast<int>(4.7e-6 * fs);
  std::vector<float> blk(4096);
  uint64_t sample = 0;
  for (int b = 0; b < 360; b++) {
    for (size_t i = 0; i < blk.size(); i++, sample++) {
      const double pos = std::fmod(static_cast<double>(sample), T);
      blk[i] = (pos < hs) ? -3.2f : (pos < 10.0e-6 * fs) ? -1.4f : 0.2f;
    }
    fe.decode(blk);
    dc.push_clean(blk);
  }
  const kp::DecoderStats locked_st = fe.stats();
  assert(!locked_st.acquiring);
  assert(dc.try_conceal(locked_st, fe.fs_demod(), 40e6, 65536, out));
  assert(out.size() == 4096);
  assert(dc.concealed_banks() == 1);
  // Exceeding kMaxConsecutiveBanks stops concealment so genuine signal loss is not masked.
  for (unsigned k = 1; k < fpv::DropoutConcealer::kMaxConsecutiveBanks; k++) {
    assert(dc.try_conceal(locked_st, fe.fs_demod(), 40e6, 65536, out));
  }
  assert(!dc.try_conceal(locked_st, fe.fs_demod(), 40e6, 65536, out));

  // Verify per-thread bad-sample prefix handoff and Windows auto unwedge default.
  assert(fpv_take_decode_bad_prefix() == 0);
  fpv_set_decode_bad_prefix(4096);
  assert(fpv_take_decode_bad_prefix() == 4096);
  assert(fpv_take_decode_bad_prefix() == 0);
#ifdef _WIN32
  fpv_set_usb_unwedge_us(-1);
  assert(fpv_effective_unwedge_us(true) == 500u);
#endif

  // End-to-end pixel-domain temporal row hold test: generate bright NTSC fields with VSync,
  // then inject a dark corrupted block tagged via fpv_set_decode_bad_prefix() and verify
  // that affected rows hold the prior field's bright pixels instead of flashing dark.
  std::vector<uint8_t> last_frame;
  int last_w = 0, last_h = 0;
  int frames_seen = 0;
  kp::FrontEnd fe_hold(40e6, 0.0, [&](const kp::Frame &f) {
    if (!f.finished()) return;
    frames_seen++;
    last_w = f.width;
    last_h = f.height;
    last_frame.assign(f.data, f.data + static_cast<size_t>(f.width) * f.height * 4);
  }, kp::DecoderOpts{}, kp::PictureOpts{.comb = true, .smooth_lines = true, .strips = false});

  const double line_len = 63.5556e-6 * fs;
  const int field_lines = 262;
  auto synth_field = [&](int parity, float active_mhz, int bad_block_idx, float bad_mhz) {
    const size_t total_samples = static_cast<size_t>(std::llround((field_lines + (parity ? 0.5 : 0.5)) * line_len));
    std::vector<float> buf(4096);
    int blk_idx = 0;
    for (size_t off = 0; off < total_samples; off += buf.size(), blk_idx++) {
      const size_t n = std::min(buf.size(), total_samples - off);
      buf.resize(n);
      const bool is_bad = (blk_idx == bad_block_idx);
      for (size_t i = 0; i < n; i++) {
        const double s = static_cast<double>(off + i);
        const int ln = static_cast<int>(s / line_len);
        const double pos_us = std::fmod(s, line_len) / fs * 1e6;
        if (ln >= 3 && ln < 6) {
          // VSync broad pulses (two 27 us low pulses per line).
          const double hpos = std::fmod(pos_us, 31.7778);
          buf[i] = (hpos < 27.0) ? -3.2f : -1.4f;
        } else if (pos_us < 4.7) {
          buf[i] = -3.2f;
        } else if (pos_us < 10.0) {
          buf[i] = -1.4f;
        } else {
          buf[i] = is_bad ? bad_mhz : active_mhz;
        }
      }
      if (is_bad) fpv_set_decode_bad_prefix(static_cast<uint32_t>(n));
      fe_hold.decode(buf);
    }
  };
  // Acquire and populate clean bright fields (active_mhz = +1.8 MHz -> bright grey/white).
  for (int f = 0; f < 10; f++) synth_field(f & 1, 1.8f, -1, 1.8f);
  assert(frames_seen >= 4 && last_w == 720 && last_h > 400);
  const uint64_t rows_before = fpv_concealed_row_count();
  // Inject a black block (-1.4 MHz) mid-field (block 40) tagged as bad; rows must hold bright pixels!
  synth_field(0, 1.8f, 40, -1.4f);
  synth_field(1, 1.8f, -1, 1.8f);
  assert(fpv_concealed_row_count() > rows_before);
}

int main() {
  test_channels();
  test_status_parse_analog();
  test_status_parse_hdz_and_scan();
  test_png_and_dvr();
  test_user_config();
  test_usb_adapter_formatting();
  test_bank_assembler_unwedge_and_recovery();
  test_dropout_concealer();
  std::printf("fpv_unit_tests: all checks passed\n");
  return 0;
}
