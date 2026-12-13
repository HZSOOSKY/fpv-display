// SPDX-License-Identifier: GPL-2.0-only
// USB adapter discovery, friendly model naming, and macOS USB 2 -> USB 3 switch helper.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace fpv {

struct UsbAdapterInfo {
  int index = 0;
  uint16_t vid = 0;
  uint16_t pid = 0;
  uint16_t rtl_pid = 0;  // wsdr::kPid8812bu / kPid8812cu / kPid8812eu
  int bus = -1;
  std::string port;
  bool superspeed = false;
  std::string chip_name;
  std::string model_name;
  bool continuous_video_capable = true;  // 8822BU supports USB3 20/40 MS/s continuous streaming
};

// Enumerate all connected Realtek 88x2 USB adapters supported by wifi-sdr.
std::vector<UsbAdapterInfo> list_usb_adapters();

// Friendly one-line description for CLI listing and HUD display.
std::string format_usb_adapter(const UsbAdapterInfo &info);

// Friendly known model name for a VID:PID pair (pure helper, unit-testable without USB hardware).
std::string known_adapter_model(uint16_t vid, uint16_t pid, uint16_t rtl_pid);

// If the specified 8822BU adapter is currently at USB 2, request a register-only USB 3 switch
// and wait for macOS/OS re-enumeration (which often moves the device onto the USB 3 root hub port).
// Uses an async bounded NO_PDN_CHIPOFF write + watchdog so macOS libusb/IOKit disconnect races
// cannot hang startup. Returns true if an adapter is present afterwards (filling updated_out if non-null).
bool ensure_adapter_usb3(const UsbAdapterInfo &target, UsbAdapterInfo *updated_out = nullptr,
                         const std::atomic<bool> *cancel = nullptr);

}  // namespace fpv
