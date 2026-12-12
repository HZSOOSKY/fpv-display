// SPDX-License-Identifier: GPL-2.0-only
#include "usb_devices.h"

#include <libusb.h>

#include <chrono>
#include <cstdio>
#include <thread>

#include "log.h"
#include "receiver.h"
#include "usbmode.h"

namespace fpv {
namespace {

std::string port_path_of(libusb_device *dev) {
  uint8_t p[8];
  const int n = libusb_get_port_numbers(dev, p, sizeof(p));
  std::string s;
  for (int i = 0; i < n; i++) s += (i ? "." : "") + std::to_string(p[i]);
  return s;
}

std::string chip_label(uint16_t rtl_pid) {
  if (rtl_pid == wsdr::kPid8812bu) return "RTL8822BU (8812BU)";
  if (rtl_pid == wsdr::kPid8812cu) return "RTL8822CU (8812CU)";
  if (rtl_pid == wsdr::kPid8812eu) return "RTL8822EU (8812EU)";
  return "Unknown";
}

bool supported_rtl_pid(uint16_t rtl_pid) {
  return rtl_pid == wsdr::kPid8812bu || rtl_pid == wsdr::kPid8812cu || rtl_pid == wsdr::kPid8812eu;
}

}  // namespace

std::string known_adapter_model(uint16_t vid, uint16_t pid, uint16_t rtl_pid) {
  if (vid == 0x2357 && pid == 0x0138) return "TP-Link Archer T3U Plus";
  if (vid == 0x2357 && pid == 0x0115) return "TP-Link Archer T4U v3";
  if (vid == 0x2357 && pid == 0x012d) return "TP-Link Archer T3U";
  if (vid == 0x0bda && pid == 0xb812) return "Realtek RTL8812BU Generic";
  if (vid == 0x0bda && pid == 0xc812) return "Realtek RTL8812CU Generic";
  if (vid == 0x0bda && pid == 0xa81a) return "Realtek RTL8812EU Generic";
  return chip_label(rtl_pid);
}

std::vector<UsbAdapterInfo> list_usb_adapters() {
  std::vector<UsbAdapterInfo> out;
  libusb_context *ctx = nullptr;
  if (libusb_init(&ctx) != 0) return out;

  libusb_device **list = nullptr;
  const ssize_t n = libusb_get_device_list(ctx, &list);
  for (ssize_t i = 0; i < n; i++) {
    libusb_device_descriptor dd{};
    if (libusb_get_device_descriptor(list[i], &dd) != 0) continue;
    const uint16_t rtl_pid = wsdr::realtek_pid(dd.idVendor, dd.idProduct);
    if (!supported_rtl_pid(rtl_pid)) continue;

    UsbAdapterInfo info;
    info.index = static_cast<int>(out.size());
    info.vid = dd.idVendor;
    info.pid = dd.idProduct;
    info.rtl_pid = rtl_pid;
    info.bus = libusb_get_bus_number(list[i]);
    info.port = port_path_of(list[i]);
    info.superspeed = libusb_get_device_speed(list[i]) >= LIBUSB_SPEED_SUPER;
    info.chip_name = chip_label(rtl_pid);
    info.model_name = known_adapter_model(dd.idVendor, dd.idProduct, rtl_pid);
    info.continuous_video_capable = (rtl_pid == wsdr::kPid8812bu);
    out.push_back(std::move(info));
  }

  if (list) libusb_free_device_list(list, 1);
  libusb_exit(ctx);
  return out;
}

std::string format_usb_adapter(const UsbAdapterInfo &info) {
  char buf[256];
  std::snprintf(buf, sizeof(buf), "[%d] %s (%04x:%04x) | %s | bus %d port %s | %s%s",
                info.index, info.model_name.c_str(), info.vid, info.pid,
                info.chip_name.c_str(), info.bus, info.port.empty() ? "?" : info.port.c_str(),
                info.superspeed ? "USB 3 SuperSpeed" : "USB 2 HighSpeed",
                info.continuous_video_capable ? "" : " [experimental/USB2-only]");
  return buf;
}

bool ensure_adapter_usb3(const UsbAdapterInfo &target, UsbAdapterInfo *updated_out) {
  if (updated_out) *updated_out = target;
  if (target.rtl_pid != wsdr::kPid8812bu || target.superspeed) return true;

  std::string detail;
  KP_LOGI("usbmode: %s at USB 2 (bus %d port %s); requesting USB 3 switch...",
          target.model_name.c_str(), target.bus, target.port.c_str());
  const auto res = wsdr::request_usb3(target.rtl_pid, target.bus, target.port, &detail, /*force=*/true);
  KP_LOGI("usbmode: switch result=%s %s", wsdr::usb3_switch_name(res), detail.c_str());
  if (res != wsdr::Usb3Switch::Requested) return true;

  // Wait for disconnect + re-enumeration (on macOS the port path often changes from the USB 2 hub to the USB 3 hub).
  std::this_thread::sleep_for(std::chrono::milliseconds(800));
  for (int attempt = 0; attempt < 30; attempt++) {
    const auto devs = list_usb_adapters();
    for (const auto &d : devs) {
      if (d.vid == target.vid && d.pid == target.pid && d.superspeed) {
        KP_LOGI("usbmode: re-enumerated as %s", format_usb_adapter(d).c_str());
        if (updated_out) *updated_out = d;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        return true;
      }
    }
    // If it came back on the same USB 2 port (USB 2 cable/hub), accept it after a few polls.
    if (attempt >= 12) {
      for (const auto &d : devs) {
        if (d.vid == target.vid && d.pid == target.pid) {
          KP_LOGI("usbmode: remained on USB 2: %s", format_usb_adapter(d).c_str());
          if (updated_out) *updated_out = d;
          return true;
        }
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
  }
  return false;
}

}  // namespace fpv
