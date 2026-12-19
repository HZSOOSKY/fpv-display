// SPDX-License-Identifier: GPL-2.0-only
#include "picture_hooks.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <mutex>

namespace {
std::atomic<bool> g_smooth_lines{true};
std::atomic<int> g_usb_depth{768};
// Keep upstream's 200 ms default to avoid false restarts (sync flicker) on transient USB hub jitter.
std::atomic<unsigned> g_usb_pkt_timeout_ms{200};
// Disabled by default: on hosts prone to RTL8822BU C2H stalls (e.g. some USB-C controllers/hubs),
// falling back from 40 MS/s to 20 MS/s increases inter-bank idle gaps unless unwedge is active.
std::atomic<bool> g_allow_rate_fallback{false};
// -1 = auto (arm 100 us on USB 3 once a C2H wedge is observed on this host).
std::atomic<int> g_usb_unwedge_us{-1};
std::atomic<bool> g_c2h_wedge_seen{false};
std::atomic<uint64_t> g_unwedge_pulses{0};

std::mutex g_usb_m;
uint16_t g_usb_pid = 0xb812;  // wsdr::kPid8812bu
int g_usb_bus = -1;
std::string g_usb_port;
}  // namespace

bool fpv_smooth_lines_enabled() { return g_smooth_lines.load(std::memory_order_relaxed); }

void fpv_set_smooth_lines(bool on) { g_smooth_lines.store(on, std::memory_order_relaxed); }

void fpv_set_target_usb(uint16_t rtl_pid, int bus, const std::string &port) {
  std::lock_guard<std::mutex> lk(g_usb_m);
  g_usb_pid = rtl_pid ? rtl_pid : 0xb812;
  g_usb_bus = bus;
  g_usb_port = port;
}

uint16_t fpv_target_usb_pid() {
  std::lock_guard<std::mutex> lk(g_usb_m);
  return g_usb_pid;
}

int fpv_target_usb_bus() {
  std::lock_guard<std::mutex> lk(g_usb_m);
  return g_usb_bus;
}

std::string fpv_target_usb_port() {
  std::lock_guard<std::mutex> lk(g_usb_m);
  return g_usb_port;
}

int fpv_usb_depth() { return g_usb_depth.load(std::memory_order_relaxed); }

void fpv_set_usb_depth(int depth) {
  g_usb_depth.store(std::clamp(depth, 32, 1024), std::memory_order_relaxed);
}

unsigned fpv_usb_pkt_timeout_ms() { return g_usb_pkt_timeout_ms.load(std::memory_order_relaxed); }

void fpv_set_usb_pkt_timeout_ms(unsigned ms) {
  g_usb_pkt_timeout_ms.store(std::clamp(ms, 20u, 1000u), std::memory_order_relaxed);
}

bool fpv_allow_rate_fallback() { return g_allow_rate_fallback.load(std::memory_order_relaxed); }

void fpv_set_allow_rate_fallback(bool allow) {
  g_allow_rate_fallback.store(allow, std::memory_order_relaxed);
}

int fpv_usb_unwedge_us() { return g_usb_unwedge_us.load(std::memory_order_relaxed); }

void fpv_set_usb_unwedge_us(int us) {
  if (us < 0) {
    g_usb_unwedge_us.store(-1, std::memory_order_relaxed);
  } else if (us == 0) {
    g_usb_unwedge_us.store(0, std::memory_order_relaxed);
  } else {
    g_usb_unwedge_us.store(std::clamp(us, 50, 5000), std::memory_order_relaxed);
  }
}

unsigned fpv_effective_unwedge_us(bool superspeed) {
  if (!superspeed) return 0;  // USB 2 packets take ~350 us and never hit the USB 3 C2H wedge
  if (const char *e = std::getenv("WSDR_WEDGE_US")) {
    const int v = std::atoi(e);
    return v <= 0 ? 0u : static_cast<unsigned>(std::clamp(v, 50, 5000));
  }
  const int configured = g_usb_unwedge_us.load(std::memory_order_relaxed);
  if (configured == 0) return 0;
  if (configured > 0) return static_cast<unsigned>(configured);
  // Auto mode (-1): on Windows USB 3 arm 500 us from start — high enough never to false-trigger on
  // normal 100-350 us USB 3 jitter, while still freeing any genuine RTL8822B C2H wedge in 0.5 ms.
  // On other hosts stay off until a wedge is observed.
#ifdef _WIN32
  return 500u;
#else
  return g_c2h_wedge_seen.load(std::memory_order_relaxed) ? 100u : 0u;
#endif
}

void fpv_note_c2h_wedge() { g_c2h_wedge_seen.store(true, std::memory_order_relaxed); }

bool fpv_c2h_wedge_seen() { return g_c2h_wedge_seen.load(std::memory_order_relaxed); }

void fpv_note_unwedge_pulse(uint64_t count) {
  if (count) g_unwedge_pulses.fetch_add(count, std::memory_order_relaxed);
}

uint64_t fpv_unwedge_pulse_count() { return g_unwedge_pulses.load(std::memory_order_relaxed); }

namespace {
thread_local uint32_t tl_decode_bad_prefix = 0;
std::atomic<uint64_t> g_concealed_rows{0};
}  // namespace

void fpv_set_decode_bad_prefix(uint32_t samples) { tl_decode_bad_prefix = samples; }

uint32_t fpv_take_decode_bad_prefix() {
  const uint32_t v = tl_decode_bad_prefix;
  tl_decode_bad_prefix = 0;
  return v;
}

void fpv_note_concealed_rows(uint64_t count) {
  if (count) g_concealed_rows.fetch_add(count, std::memory_order_relaxed);
}

uint64_t fpv_concealed_row_count() { return g_concealed_rows.load(std::memory_order_relaxed); }

bool fpv_conceal_disabled() {
  static const bool off = (std::getenv("FPV_NO_CONCEAL") != nullptr);
  return off;
}
