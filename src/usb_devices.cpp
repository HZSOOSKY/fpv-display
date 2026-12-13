// SPDX-License-Identifier: GPL-2.0-only
#include "usb_devices.h"

#include <libusb.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "log.h"
#include "receiver.h"
#include "usbmode.h"

namespace fpv {
namespace {

using clk = std::chrono::steady_clock;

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

bool sleep_cancelable(int total_ms, const std::atomic<bool> *cancel) {
  const auto end = clk::now() + std::chrono::milliseconds(total_ms);
  while (clk::now() < end) {
    if (cancel && cancel->load(std::memory_order_relaxed)) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
  }
  return !(cancel && cancel->load(std::memory_order_relaxed));
}

// Short-timeout Realtek vendor EP0 register helpers for USB 2 -> USB 3 mode switch.
uint32_t rtl_r(libusb_device_handle *h, uint16_t addr, int len) {
  uint8_t b[4] = {};
  const int rc = libusb_control_transfer(h, 0xC0, 0x05, addr, 0, b, static_cast<uint16_t>(len), 500);
  if (rc != len) throw std::runtime_error(std::string("read reg failed: ") + libusb_error_name(rc));
  uint32_t v = 0;
  std::memcpy(&v, b, static_cast<size_t>(len));
  return v;
}

void rtl_w(libusb_device_handle *h, uint16_t addr, uint32_t val, int len) {
  uint8_t b[4] = {};
  std::memcpy(b, &val, 4);
  const int rc = libusb_control_transfer(h, 0x40, 0x05, addr, 0, b, static_cast<uint16_t>(len), 500);
  if (rc != len) throw std::runtime_error(std::string("write reg failed: ") + libusb_error_name(rc));
}

// Send the final NO_PDN_CHIPOFF (0xc4 |= BIT17) write asynchronously with a hard wall-clock bound.
// Because this register write causes an immediate USB hardware disconnect, macOS's Darwin libusb
// backend can hang in synchronous libusb_control_transfer() or libusb_release_interface() if the
// disconnect races with IOKit's DeviceRequestAsyncTO completion callback.
struct AsyncCtrlCtx {
  std::atomic<bool> done{false};
  std::atomic<bool> orphaned{false};
  uint8_t buf[LIBUSB_CONTROL_SETUP_SIZE + 4]{};
};

void LIBUSB_CALL async_ctrl_cb(libusb_transfer *x) {
  auto *c = static_cast<AsyncCtrlCtx *>(x->user_data);
  c->done.store(true, std::memory_order_release);
  if (c->orphaned.load(std::memory_order_acquire)) {
    delete c;
    libusb_free_transfer(x);
  }
}

void send_chipoff_bounded(libusb_context *ctx, libusb_device_handle *h, uint32_t pad_off) {
  auto *c = new AsyncCtrlCtx();
  libusb_fill_control_setup(c->buf, 0x40, 0x05, 0x00c4, 0, 4);
  std::memcpy(c->buf + LIBUSB_CONTROL_SETUP_SIZE, &pad_off, 4);

  libusb_transfer *x = libusb_alloc_transfer(0);
  if (!x) {
    delete c;
    return;
  }
  libusb_fill_control_transfer(x, h, c->buf, async_ctrl_cb, c, 200);
  if (libusb_submit_transfer(x) != 0) {
    libusb_free_transfer(x);
    delete c;
    return;
  }

  const auto dl = clk::now() + std::chrono::milliseconds(300);
  while (!c->done.load(std::memory_order_acquire) && clk::now() < dl) {
    timeval tv{0, 10000};
    libusb_handle_events_timeout_completed(ctx, &tv, nullptr);
  }
  if (!c->done.load(std::memory_order_acquire)) {
    libusb_cancel_transfer(x);
    const auto cdl = clk::now() + std::chrono::milliseconds(100);
    while (!c->done.load(std::memory_order_acquire) && clk::now() < cdl) {
      timeval tv{0, 10000};
      libusb_handle_events_timeout_completed(ctx, &tv, nullptr);
    }
  }
  if (c->done.load(std::memory_order_acquire)) {
    libusb_free_transfer(x);
    delete c;
  } else {
    // Still pending inside IOKit after cancel: let callback free it if it ever fires.
    c->orphaned.store(true, std::memory_order_release);
  }
}

struct SwitchShared {
  std::mutex m;
  std::condition_variable cv;
  wsdr::Usb3Switch res = wsdr::Usb3Switch::Failed;
  std::string detail;
  bool requested = false;  // NO_PDN_CHIPOFF was sent; safe to start polling USB 3 even if teardown stalls
  bool finished = false;
};

wsdr::Usb3Switch request_usb3_safe(uint16_t pid, int bus, const std::string &port, std::string *detail,
                                   const std::atomic<bool> *cancel) {
  if (pid != wsdr::kPid8812bu) return wsdr::Usb3Switch::Unsupported;

  auto shared = std::make_shared<SwitchShared>();
  std::thread worker([shared, pid, bus, port]() {
    auto finish = [&](wsdr::Usb3Switch r, const std::string &d) {
      std::lock_guard<std::mutex> lk(shared->m);
      shared->res = r;
      shared->detail = d;
      shared->finished = true;
      shared->cv.notify_all();
    };

    libusb_context *ctx = nullptr;
    if (libusb_init(&ctx) != 0) {
      finish(wsdr::Usb3Switch::Failed, "libusb_init failed");
      return;
    }

    libusb_device **list = nullptr;
    const ssize_t n = libusb_get_device_list(ctx, &list);
    libusb_device *dev = nullptr;
    for (ssize_t i = 0; i < n; i++) {
      libusb_device_descriptor dd{};
      if (libusb_get_device_descriptor(list[i], &dd) == 0 &&
          wsdr::realtek_pid(dd.idVendor, dd.idProduct) == pid &&
          libusb_get_bus_number(list[i]) == bus && port_path_of(list[i]) == port) {
        dev = libusb_ref_device(list[i]);
        break;
      }
    }
    if (list) libusb_free_device_list(list, 1);

    if (!dev) {
      libusb_exit(ctx);
      finish(wsdr::Usb3Switch::Failed, "adapter not found");
      return;
    }
    if (libusb_get_device_speed(dev) >= LIBUSB_SPEED_SUPER) {
      libusb_unref_device(dev);
      libusb_exit(ctx);
      finish(wsdr::Usb3Switch::NotNeeded, {});
      return;
    }

    libusb_device_handle *h = nullptr;
    if (const int rc = libusb_open(dev, &h); rc != 0) {
      libusb_unref_device(dev);
      libusb_exit(ctx);
      finish(wsdr::Usb3Switch::Failed, std::string("open: ") + libusb_error_name(rc));
      return;
    }
    libusb_unref_device(dev);

    libusb_set_auto_detach_kernel_driver(h, 1);
    if (const int rc = libusb_claim_interface(h, 0); rc != 0) {
      libusb_close(h);
      libusb_exit(ctx);
      finish(wsdr::Usb3Switch::Failed, std::string("claim: ") + libusb_error_name(rc));
      return;
    }

    bool disconnected = false;
    wsdr::Usb3Switch res = wsdr::Usb3Switch::Failed;
    std::string det;
    try {
      if (rtl_r(h, 0xff, 1) == 0x20) {
        res = wsdr::Usb3Switch::NotNeeded;
      } else {
        uint32_t pad = rtl_r(h, 0xc4, 4);
        if (!(pad & ((3u << 18) | (1u << 20)))) {
          res = wsdr::Usb3Switch::Unsupported;
        } else {
          // halmac set_usb_mode_88xx (force=true for cold-plugged macOS adapters)
          rtl_w(h, 0x10c3, rtl_r(h, 0x10c3, 1) & ~1u, 1);
          pad = (pad & ~(3u << 18)) | (2u << 18) | (1u << 16);  // USB23_SW_MODE=U3, RSM_EN
          rtl_w(h, 0xc4, pad, 4);
          rtl_w(h, 0xc5, 4, 1);
          rtl_w(h, 0x04, rtl_r(h, 0x04, 2) | (1u << 9), 2);     // SYS_PW_CTRL: APFM_OFFMAC
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
          pad = rtl_r(h, 0xc4, 4);

          // Trigger disconnect asynchronously with bounded wait.
          send_chipoff_bounded(ctx, h, pad | (1u << 17));
          disconnected = true;
          res = wsdr::Usb3Switch::Requested;
        }
      }
    } catch (const std::exception &e) {
      res = wsdr::Usb3Switch::Failed;
      det = e.what();
    }

    if (disconnected) {
      // Notify caller immediately so macOS teardown races in libusb_close/libusb_exit cannot stall startup.
      {
        std::lock_guard<std::mutex> lk(shared->m);
        shared->res = res;
        shared->detail = det;
        shared->requested = true;
      }
      shared->cv.notify_all();
      // Skip libusb_release_interface() on a disconnected device (known macOS IOKit hang trigger).
      libusb_close(h);
      libusb_exit(ctx);
      std::lock_guard<std::mutex> lk(shared->m);
      shared->finished = true;
      shared->cv.notify_all();
    } else {
      libusb_release_interface(h, 0);
      libusb_close(h);
      libusb_exit(ctx);
      finish(res, det);
    }
  });

  // Watchdog: wait up to 2.5 s for either completion or NO_PDN_CHIPOFF dispatch.
  const auto dl = clk::now() + std::chrono::milliseconds(2500);
  {
    std::unique_lock<std::mutex> lk(shared->m);
    while (!shared->finished && !shared->requested && clk::now() < dl) {
      if (cancel && cancel->load(std::memory_order_relaxed)) break;
      shared->cv.wait_for(lk, std::chrono::milliseconds(50));
    }
    if (shared->requested && !shared->finished) {
      // Give libusb_close/libusb_exit a brief window to complete cleanly before detaching.
      shared->cv.wait_for(lk, std::chrono::milliseconds(400), [&] { return shared->finished; });
    }
    if (shared->finished) {
      const wsdr::Usb3Switch r = shared->res;
      if (detail) *detail = shared->detail;
      lk.unlock();
      worker.join();
      return r;
    }
    if (shared->requested) {
      if (detail) *detail = "(macOS USB teardown detached)";
      lk.unlock();
      worker.detach();
      return wsdr::Usb3Switch::Requested;
    }
  }

  // Watchdog expired (or user canceled) while stuck in IOKit/libusb.
  worker.detach();
  if (detail) *detail = (cancel && cancel->load()) ? "canceled" : "USB 3 switch timed out in libusb";
  return wsdr::Usb3Switch::Failed;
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

bool ensure_adapter_usb3(const UsbAdapterInfo &target, UsbAdapterInfo *updated_out,
                         const std::atomic<bool> *cancel) {
  if (updated_out) *updated_out = target;
  if (target.rtl_pid != wsdr::kPid8812bu || target.superspeed) return true;

  std::string detail;
  KP_LOGI("usbmode: %s at USB 2 (bus %d port %s); requesting USB 3 switch...",
          target.model_name.c_str(), target.bus, target.port.c_str());
  const auto res = request_usb3_safe(target.rtl_pid, target.bus, target.port, &detail, cancel);
  KP_LOGI("usbmode: switch result=%s %s", wsdr::usb3_switch_name(res), detail.c_str());
  if (cancel && cancel->load(std::memory_order_relaxed)) return false;
  if (res != wsdr::Usb3Switch::Requested) return true;

  // Wait for disconnect + re-enumeration (on macOS the port path often changes from the USB 2 hub to the USB 3 hub).
  if (!sleep_cancelable(800, cancel)) return false;
  for (int attempt = 0; attempt < 28; attempt++) {
    if (cancel && cancel->load(std::memory_order_relaxed)) return false;
    const auto devs = list_usb_adapters();
    for (const auto &d : devs) {
      if (d.vid == target.vid && d.pid == target.pid && d.superspeed) {
        KP_LOGI("usbmode: re-enumerated as %s", format_usb_adapter(d).c_str());
        if (updated_out) *updated_out = d;
        sleep_cancelable(250, cancel);
        return true;
      }
    }
    // If it came back on the same USB 2 port (USB 2 cable/hub), accept it after a few polls.
    if (attempt >= 10) {
      for (const auto &d : devs) {
        if (d.vid == target.vid && d.pid == target.pid) {
          KP_LOGI("usbmode: remained on USB 2: %s", format_usb_adapter(d).c_str());
          if (updated_out) *updated_out = d;
          return true;
        }
      }
    }
    if (!sleep_cancelable(180, cancel)) return false;
  }
  return false;
}

}  // namespace fpv
