// SPDX-License-Identifier: GPL-2.0-only
// Optimized Bulk-IN EP 0x84 InOrderReader for Windows WinUSB RAW_IO + cross-platform fallback.
// Overrides third_party/wifi-sdr/src/bulkin88xx.h via CMake include order without modifying submodules.
#pragma once

#include <libusb.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#include <malloc.h>
#endif

namespace wsdr {

inline void orphan_transfer(libusb_transfer *x, std::vector<uint8_t> &&buf) {
  struct Orphan {
    std::vector<uint8_t> buf;
    static void LIBUSB_CALL done(libusb_transfer *t) {
      delete static_cast<Orphan *>(t->user_data);
      libusb_free_transfer(t);
    }
  };
  x->user_data = new Orphan{std::move(buf)};
  x->callback = Orphan::done;
}

inline void orphan_transfer_slab(libusb_transfer *x, std::shared_ptr<uint8_t> slab) {
  struct Orphan {
    std::shared_ptr<uint8_t> slab;
    static void LIBUSB_CALL done(libusb_transfer *t) {
      delete static_cast<Orphan *>(t->user_data);
      libusb_free_transfer(t);
    }
  };
  x->user_data = new Orphan{std::move(slab)};
  x->callback = Orphan::done;
}

#if defined(__EMSCRIPTEN__) && defined(WSDR_JS_BULKIN)
}  // namespace wsdr
#include "bulkin_js.h"
namespace wsdr {
#else
class InOrderReader {
 public:
  static constexpr size_t kMinDepth = 64;

  InOrderReader(libusb_device_handle *h, libusb_context *ctx, int depth, size_t bytes = 16384)
      : _h(h), _ctx(ctx), _want(static_cast<size_t>(std::max(depth, 1))), _bytes(bytes) {}
  ~InOrderReader() { stop(); }

  void start() {
    // Page-align each transfer buffer (4096 B) inside a single contiguous slab so Windows WinUSB RAW_IO
    // maps every 16 KiB transfer to exactly 4 physical pages instead of 5 (reducing MDL & xHCI TRB overhead).
    const size_t stride = (_bytes + 4095u) & ~size_t(4095u);
    const size_t total = _want * stride;
#ifdef _WIN32
    uint8_t *raw = static_cast<uint8_t *>(_aligned_malloc(total, 4096));
    if (!raw) throw std::bad_alloc();
    _slab = std::shared_ptr<uint8_t>(raw, [](uint8_t *p) { _aligned_free(p); });
#else
    void *mem = nullptr;
    if (posix_memalign(&mem, 4096, total) != 0 || !mem) throw std::bad_alloc();
    _slab = std::shared_ptr<uint8_t>(static_cast<uint8_t *>(mem), [](uint8_t *p) { std::free(p); });
#endif
    _slots.resize(_want);
    for (size_t i = 0; i < _slots.size(); i++) {
      Slot &s = _slots[i];
      s.buf = _slab.get() + i * stride;
      s.completed = 0;
      s.x = libusb_alloc_transfer(0);
      if (!s.x) throw std::runtime_error("libusb_alloc_transfer");
      libusb_fill_bulk_transfer(s.x, _h, 0x84, s.buf, static_cast<int>(_bytes), cb, &s, 0);
      if (const int rc = post(i)) {
        if (rc != LIBUSB_ERROR_NO_MEM || i < kMinDepth)
          throw std::runtime_error(std::string("bulk-IN submit: ") + libusb_error_name(rc));
        libusb_free_transfer(s.x);
        s.x = nullptr;
        _slots.resize(i);
        break;
      }
    }
  }

  size_t depth() const { return _slots.size(); }

  size_t ready() {
    timeval tv{0, 0};
    libusb_handle_events_timeout_completed(_ctx, &tv, nullptr);
    size_t n = 0;
    for (const size_t i : _fifo) {
      if (!_slots[i].completed) break;
      n++;
    }
    return n;
  }

  struct Done {
    const uint8_t *data;
    int len;
    int status;
  };

  bool next(Done &d, unsigned timeout_ms) {
    const size_t i = _fifo.front();
    Slot &s = _slots[i];
    if (!s.completed) {
      const auto dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
      while (!s.completed) {
        const bool late = std::chrono::steady_clock::now() >= dl;
        timeval tv{0, late ? 0 : 2000};
        const int rc = libusb_handle_events_timeout_completed(_ctx, &tv, &s.completed);
        if (rc < 0 && rc != LIBUSB_ERROR_INTERRUPTED)
          throw std::runtime_error(std::string("libusb events: ") + libusb_error_name(rc));
        if (late && !s.completed) return false;
      }
    }
    d = {s.buf, s.x->actual_length, s.x->status};
    return true;
  }

  void release() {
    const size_t i = _fifo.front();
    _fifo.pop_front();
    submit(i);
  }

  void drain(unsigned ms) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    Done d;
    while (std::chrono::steady_clock::now() < end)
      if (next(d, 1)) release();
  }

  void stop() {
    for (auto &s : _slots)
      if (s.x && !s.completed) libusb_cancel_transfer(s.x);
    for (int n = 0; n < 500; n++) {
      bool any = false;
      for (auto &s : _slots) any |= s.x && !s.completed;
      if (!any) break;
      timeval tv{0, 2000};
      libusb_handle_events_timeout_completed(_ctx, &tv, nullptr);
    }
    for (auto &s : _slots) {
      if (!s.x) continue;
      if (!s.completed)
        orphan_transfer_slab(s.x, _slab);
      else
        libusb_free_transfer(s.x);
      s.x = nullptr;
      s.completed = 1;
    }
    _fifo.clear();
    _slots.clear();
    _slab.reset();
  }

 private:
  struct Slot {
    libusb_transfer *x = nullptr;
    uint8_t *buf = nullptr;
    int completed = 0;
  };

  static void LIBUSB_CALL cb(libusb_transfer *x) { static_cast<Slot *>(x->user_data)->completed = 1; }

  int post(size_t i) {
    _slots[i].completed = 0;
    if (const int rc = libusb_submit_transfer(_slots[i].x)) {
      _slots[i].completed = 1;
      return rc;
    }
    _fifo.push_back(i);
    return 0;
  }

  void submit(size_t i) {
    if (const int rc = post(i))
      throw std::runtime_error(std::string("bulk-IN submit: ") + libusb_error_name(rc));
  }

  libusb_device_handle *_h;
  libusb_context *_ctx;
  size_t _want;
  size_t _bytes;
  std::shared_ptr<uint8_t> _slab;
  std::vector<Slot> _slots;
  std::deque<size_t> _fifo;
};
#endif
}  // namespace wsdr
