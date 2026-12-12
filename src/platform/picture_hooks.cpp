// SPDX-License-Identifier: GPL-2.0-only
#include "picture_hooks.h"

#include <atomic>
#include <mutex>

namespace {
std::atomic<bool> g_smooth_lines{true};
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
