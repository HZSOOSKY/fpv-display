// SPDX-License-Identifier: GPL-2.0-only
// Unit tests for channel parsing and Radio::status_json() parser (no hardware required).
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

#include "channels.h"
#include "status_parse.h"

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

int main() {
  test_channels();
  test_status_parse_analog();
  test_status_parse_hdz_and_scan();
  std::printf("fpv_unit_tests: all checks passed\n");
  return 0;
}
