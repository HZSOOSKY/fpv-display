// SPDX-License-Identifier: GPL-2.0-only
// Unit tests for channel parsing and Radio::status_json() parser (no hardware required).
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "channels.h"
#include "config.h"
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

int main() {
  test_channels();
  test_status_parse_analog();
  test_status_parse_hdz_and_scan();
  test_png_and_dvr();
  test_user_config();
  test_usb_adapter_formatting();
  std::printf("fpv_unit_tests: all checks passed\n");
  return 0;
}
