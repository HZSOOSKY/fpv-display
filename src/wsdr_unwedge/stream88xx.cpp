// SPDX-License-Identifier: GPL-2.0-only
// Stream8822b::run with on-chip C2H RX-DMA unwedge pulse, host-side unwedge fallback, and BankAssembler.
// Based on gilankpam/wifi-sdr src/stream88xx.cpp with C2H wedge recovery ported from Auburn/fpvDROID.
#include "stream88xx.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "bank_assembler.h"
#include "bulkin88xx.h"
#include "c2h88xx.h"
#include "cpu88xx.h"
#include "picture_hooks.h"
#include "stream8822b.h"

namespace wsdr {

namespace {
using clk = std::chrono::steady_clock;

constexpr uint32_t kStateOff = 0x1000;
constexpr uint32_t kRecOff = 0x1100;
constexpr uint32_t kTrailerOcp = 0x18701000u;
constexpr uint32_t kIgiTabOcp = kTrailerOcp + 0x800;
constexpr uint16_t kIgiTabReg = 0x8800;
constexpr uint32_t kBankCpu[2] = {0xB87A0000u, 0xB87B0000u};
constexpr uint32_t kBankC2h[2] = {0x16000u, 0x06000u};
constexpr unsigned kStartRetries = 2;

std::string chip_state(Reg &r, Cpu8822b &cpu) {
  try {
    const uint32_t now = r.r32(0x0568);
    uint32_t s[5];
    cpu.dmem_read(kStateOff, s, sizeof s);
    char b[320];
    std::snprintf(b, sizeof b,
                  "; magic %08x seq %u state %u t_arm %u now %u r294 %08x r7c0 %08x r288 %08x r284 %08x r280 %08x "
                  "r10c %08x r290 %08x",
                  s[0], s[1], s[2], s[4], now, r.r32(0x0294), r.r32(0x07C0), r.r32(0x0288), r.r32(0x0284),
                  r.r32(0x0280), r.r32(0x010C), r.r32(0x0290));
    return b;
  } catch (const std::exception &e) {
    return std::string("; state unreadable: ") + e.what();
  }
}

// Detect RTL8822B C2H engine wedge: 0x0294 BIT16 remains pending across 2 ms after a transfer timeout.
bool c2h_wedged(Reg &r) {
  try {
    if (!(r.r32(0x0294) & 0x10000u)) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    return (r.r32(0x0294) & 0x10000u) != 0;
  } catch (...) {
    return false;
  }
}

// Host-side fallback RX-DMA pulse (REG_CR 0x100 bits 1 and 3: HCI_RXDMA_EN + RXDMA_EN) for a wedge
// that occurred before on-chip unwedge was armed or slipped past it.
void host_unwedge(Reg &r) {
  const uint16_t cr = r.r16(0x0100);
  r.w16(0x0100, static_cast<uint16_t>(cr & ~0x000Au));
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  r.w16(0x0100, cr);
}

// Disable USB 3.0 U1/U2 Link Power Management on the device (CLEAR_FEATURE U1_ENABLE=48, U2_ENABLE=49)
// and apply Realtek's official 8822B Cut-D USB 3 PHY tuning (rtw8822b.c usb3_param_8822b: reg 0x01 = 0xA841).
// Prevents laptop USB-C xHCI controllers (e.g. MacBook Air) from dipping the SuperSpeed link into U1/U2
// between banks or running with uncalibrated Cut-D SerDes equalization.
void tune_usb3_link(Session &s, Reg &r) {
  if (!s.superspeed()) return;
  static std::atomic<bool> logged{false};
  const int rc_u1 = libusb_control_transfer(s.handle(), 0x00, 1, 48, 0, nullptr, 0, 500);
  const int rc_u2 = libusb_control_transfer(s.handle(), 0x00, 1, 49, 0, nullptr, 0, 500);
  uint16_t phy_before = 0, phy_after = 0;
  bool phy_written = false;
  try {
    const uint32_t sys_cfg1 = r.r32(0x00F0);
    const uint32_t cut = (sys_cfg1 >> 12) & 0xFu;
    if (cut == 3) {  // Cut D
      r.w8(0xFF0C, 0x41);  // addr 0x01 | BIT_USB3_PHY_ADR_RD
      phy_before = static_cast<uint16_t>((r.r32(0xFF0C) >> 8) & 0xFFFFu);
      if (phy_before != 0xA841u) {
        r.w8(0xFF0D, 0x41);
        r.w8(0xFF0E, 0xA8);
        r.w8(0xFF0C, 0x81);  // addr 0x01 | BIT_USB3_PHY_ADR_WR
        phy_written = true;
      }
      r.w8(0xFF0C, 0x41);
      phy_after = static_cast<uint16_t>((r.r32(0xFF0C) >> 8) & 0xFFFFu);
    }
  } catch (...) {
  }
  if (!logged.exchange(true)) {
    std::fprintf(stderr, "stream: USB 3 link tune: clear U1=%d U2=%d, cut-D PHY[0x01] 0x%04x -> 0x%04x%s\n",
                 rc_u1, rc_u2, phy_before, phy_after, phy_written ? " (updated)" : "");
  }
}

#ifdef _WIN32
// Enable WinUSB RAW_IO policy on bulk-IN EP 0x84 during continuous streaming (all InOrderReader
// transfers are 16384 B, an exact multiple of 512/1024 B MaxPacketSize). Without RAW_IO, WinUSB
// serializes bulk-IN reads internally and causes periodic bank overruns / dropped frames on USB 3.
struct WinUsbRawIoGuard {
  libusb_device_handle *h = nullptr;
  bool active = false;
  explicit WinUsbRawIoGuard(libusb_device_handle *handle) : h(handle) {
    static std::atomic<bool> logged{false};
    const int sup = libusb_endpoint_supports_raw_io(h, 0x84);
    int rc = -99;
    if (sup > 0) {
      rc = libusb_endpoint_set_raw_io(h, 0x84, 1);
      active = (rc == 0);
    }
    if (!logged.exchange(true)) {
      const int max_sz = (sup > 0) ? libusb_get_max_raw_io_transfer_size(h, 0x84) : 0;
      std::fprintf(stderr, "stream: WinUSB RAW_IO on EP 0x84: supported=%d set=%d max_transfer=%d\n",
                   sup, rc, max_sz);
    }
  }
  ~WinUsbRawIoGuard() {
    if (active && h) {
      libusb_endpoint_set_raw_io(h, 0x84, 0);
    }
  }
};
#endif

}  // namespace

StreamStats Stream8822b::run(const std::function<bool(const uint8_t *, const BankInfo &)> &on_bank,
                             const std::atomic<bool> *stop) {
  StreamStats st;
  if (_c.gapped && _c.synthetic) {
    st.error = "gapped mode needs live data";
    return st;
  }
  Reg &r = _s.reg();
  std::optional<C2hRxPath> rx;
  La8822b la(r);
  LaRingCfg la_cfg = _c.la;
  la_cfg.filter_rx = false;
  Cpu8822b cpu(r);
#ifdef _WIN32
  std::optional<WinUsbRawIoGuard> raw_io_guard;
#endif
  InOrderReader rd(_s.handle(), _s.context(), _c.depth);
  const uint32_t period5 = 512u << (_c.la.rate_sel + _c.clk_shift);
  const int32_t guard5 = _c.guard_us * 5;
  const uint32_t skip5 = _c.drop_late && _c.skip_late_us > 0 && !_c.gapped && !_c.synthetic
                             ? static_cast<uint32_t>(std::max(1.0, _c.skip_late_us * 5))
                             : 0;
  const unsigned unwedge_us = fpv_effective_unwedge_us(_s.superspeed());
  if (unwedge_us > 0) {
    std::fprintf(stderr, "stream: on-chip C2H RX-DMA unwedge armed (%u us)\n", unwedge_us);
  }

  uint8_t data_desc[24], trl_desc[24];
  BankAssembler::make_desc(data_desc, kChunk);
  BankAssembler::make_desc(trl_desc, kTrailerPayload);
  const auto t0 = clk::now();
  Marks *mk = _c.marks;
  const auto mark = [&](Marks::tp Marks::*m) {
    if (mk) mk->*m = clk::now();
  };
  mark(&Marks::entered);

  struct {
    uint16_t reg;
    uint8_t keep;
  } igi_reg[2] = {{0x0C50, 0}, {0x0E50, 0}};
  enum class Op : uint8_t { Tab, Write, Check };
  struct Step {
    Op op;
    uint8_t reg;
  };
  static constexpr Step kBoth[] = {{Op::Tab, 0}, {Op::Write, 0}, {Op::Write, 1}, {Op::Check, 0}, {Op::Check, 1}};
  static constexpr Step kEach[] = {{Op::Tab, 0}, {Op::Write, 0}, {Op::Check, 0},
                                   {Op::Tab, 1}, {Op::Write, 1}, {Op::Check, 1}};
  const bool live = _c.live_igi && _c.la.igi >= 0 && !_c.gapped && !_c.synthetic;
  std::span<const Step> prog = kBoth;
  int live_ph = -1, live_want = 0, live_applied = 0, live_fails = 0;
  bool mixed = false;
  uint64_t write_bound = 0;

  const auto live_gain = [&](uint64_t seq) {
    if (live_ph < 0) {
      const int w = _c.live_igi->load(std::memory_order_relaxed) & 0x7F;
      if (w == live_applied) return;
      live_want = w;
      live_ph = live_fails = 0;
    }
    const Step &op = prog[live_ph];
    const auto &g = igi_reg[op.reg];
    const uint8_t v = static_cast<uint8_t>(live_want | g.keep);
    const auto again = [&] {
      while (prog[live_ph].op != Op::Tab) live_ph--;
    };
    try {
      switch (op.op) {
        case Op::Tab:
          r.r8(static_cast<uint16_t>(kIgiTabReg + v));
          live_ph++;
          break;
        case Op::Write:
          mixed = true;
          write_bound = seq + rd.ready() / 5 + 3;
          r.w8(g.reg, v);
          live_ph++;
          break;
        case Op::Check:
          if (r.r8(g.reg) == v) {
            if (++live_ph == static_cast<int>(prog.size())) {
              live_applied = live_want;
              live_ph = -1;
            }
            break;
          }
          if (++live_fails > 16) throw std::runtime_error("live gain: the IGI write does not hold");
          again();
      }
    } catch (const UsbError &e) {
      if (e.code != LIBUSB_ERROR_PIPE) throw;
      if (++live_fails > 16) throw;
      if (_c.gain_retries) _c.gain_retries->fetch_add(1, std::memory_order_relaxed);
      again();
    }
  };

  const auto bank_gain = [&](uint64_t seq) {
    if (mixed && live_ph < 0 && seq >= write_bound) mixed = false;
    return mixed ? -1 : live_applied;
  };

  const auto start = [&](bool rxdma_cycle = false) {
    cpu.load(stream8822b_bin, stream8822b_bin_len);
    mark(&Marks::loaded);
    if (rxdma_cycle) {
      const uint8_t cr = r.r8(0x0100);
      r.w8(0x0100, static_cast<uint8_t>(cr & ~0x0A));
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      r.w8(0x0100, cr);
    }
    rx->apply(true);
    la.configure(la_cfg);
    for (auto &g : igi_reg) g.keep = r.r8(g.reg) & 0x80;
    prog = igi_reg[0].keep == igi_reg[1].keep ? std::span<const Step>(kBoth) : std::span<const Step>(kEach);
    live_ph = -1;
    live_applied = _c.la.igi;
    mixed = false;
    if (_c.synthetic) {
      std::vector<uint8_t> pat(kBankBytes);
      for (int b = 0; b < 2; b++) {
        for (size_t i = 0; i < kBankBytes; i++) pat[i] = BankAssembler::synth_fill(b, i);
        r.sram_write(La8822b::kRingOcp + static_cast<uint32_t>(b) * kBankBytes, pat.data(), pat.size());
      }
    }
    uint8_t trl[24 + kTrailerPayload] = {};
    std::memcpy(trl, trl_desc, 24);
    r.sram_write(kTrailerOcp, trl, sizeof trl);

    // +0x28 unwedge_us, +0x2C t_req (0), +0x30 rx_pulses (0), +0x34 skip5, +0x38 banks skipped (0)
    uint32_t state[15] = {0, 0, 0, 0, 0, _c.synthetic ? 0u : 1u, period5, static_cast<uint32_t>(guard5), 0,
                          _c.gapped ? 1u : 0u, unwedge_us, 0, 0, skip5, 0};
    std::memcpy(&state[8], data_desc, 4);
    cpu.dmem_write(kStateOff, state, sizeof state);
    uint32_t rec[2][16] = {};
    for (int b = 0; b < 2; b++) {
      rec[b][0] = kBankCpu[b];
      for (int k = 0; k < 4; k++) {
        const uint32_t d = static_cast<uint32_t>(BankAssembler::chunk_off(k) - 24);
        rec[b][1 + 2 * k] = kBankCpu[b] + d;
        rec[b][2 + 2 * k] = c2h_request(kBankC2h[b] + d);
      }
    }
    cpu.dmem_write(kRecOff, rec, sizeof rec);
    {
      uint8_t tab[256];
      for (int i = 0; i < 256; i++) tab[i] = static_cast<uint8_t>(i);
      if (!_c.tab_words.empty()) {
        if (_c.tab_words.size() > kTabWordsMax) throw std::invalid_argument("tab_words: too many");
        r.sram_write(kIgiTabOcp + (kTabWordsReg - kIgiTabReg), _c.tab_words.data(), _c.tab_words.size() * 4);
      }
      r.sram_write(kIgiTabOcp, tab, sizeof tab);
    }
    mark(&Marks::configured);

    rd.start();
    st.depth = static_cast<unsigned>(rd.depth());
    rd.drain(_c.drain_ms);
    mark(&Marks::posted);
    cpu.start();
    const auto p0 = clk::now();
    while (r.r8(0x07C0) != 0xCB && clk::now() - p0 < std::chrono::milliseconds(1)) {
    }
    mark(&Marks::armed);
  };

  const auto next = [&](InOrderReader::Done &d, unsigned ms) {
    for (unsigned waited = 0;; waited += 20) {
      if (rd.next(d, std::min(20u, ms - waited))) return true;
      if (waited + 20 >= ms || (stop && *stop)) return false;
    }
  };

  const unsigned first_ms =
      std::max(20u, static_cast<unsigned>((4 * period_us() + std::max(_c.guard_us, 0)) / 1000));
  bool wedged = false;
  bool got_first = false;
  try {
    tune_usb3_link(_s, r);
#ifdef _WIN32
    raw_io_guard.emplace(_s.handle());
#endif
    rx.emplace(r);
    la.snapshot();
    start();

    BankAssembler as(_c, st);
    const bool log_stats = (std::getenv("FPV_USB_STATS") != nullptr);
    uint64_t stat_banks = 0, stat_prev_drops = 0, stat_prev_skips = 0, stat_prev_strays = 0;
    unsigned stat_prev_pulses = 0, stat_prev_mended = 0;
    double stat_late_sum = 0, stat_ship_sum = 0, stat_end_sum = 0;
    double stat_late_max = -1e9, stat_ship_max = 0, stat_end_max = -1e9;
    double stat_wait_max_us = 0, stat_feed_max_us = 0, stat_rel_max_us = 0, stat_gain_max_us = 0, stat_bank_max_us = 0;
    auto stat_t0 = clk::now();
    for (;;) {
      const bool first = as.seq() == 0 && as.part() == 0;
      if (stop && *stop && as.part() == 0 && !as.holding()) break;

      InOrderReader::Done d;
      const bool retry = first && !as.holding() && st.start_retries < kStartRetries;
      const auto t_wait0 = log_stats ? clk::now() : clk::time_point{};
      if (!next(d, retry ? first_ms : _c.pkt_timeout_ms)) {
        if (stop && *stop) break;
        if (as.holding()) {
          as.nothing_followed();
          continue;
        }
        if (c2h_wedged(r)) {
          wedged = true;
          fpv_note_c2h_wedge();
          throw std::runtime_error("C2H wedged (bank " + std::to_string(as.seq()) + " part " +
                                   std::to_string(as.part()) + ")" + chip_state(r, cpu));
        }
        const std::string why = first ? chip_state(r, cpu) : "";
        if (retry) {
          std::fprintf(stderr, "stream: no first packet in %u ms, starting again%s\n", first_ms, why.c_str());
          st.start_retries++;
          cpu.halt();
          rd.stop();
          start(true);
          continue;
        }
        throw std::runtime_error("no packet within timeout (bank " + std::to_string(as.seq()) + " part " +
                                 std::to_string(as.part()) + ")" + why);
      }
      const auto t_feed0 = log_stats ? clk::now() : clk::time_point{};
      double wait_us = 0;
      if (log_stats && got_first) {
        wait_us = std::chrono::duration<double, std::micro>(t_feed0 - t_wait0).count();
        if (wait_us > stat_wait_max_us) stat_wait_max_us = wait_us;
      }

      if (!got_first) {
        got_first = true;
        mark(&Marks::first_pkt);
      }
      if (d.status != LIBUSB_TRANSFER_COMPLETED) {
        throw std::runtime_error("bulk-IN status " + std::to_string(d.status));
      }
      const bool whole = as.feed(d.data, d.len);
      const auto t_rel0 = log_stats ? clk::now() : clk::time_point{};
      rd.release();
      if (log_stats) {
        const auto t_rel1 = clk::now();
        const double feed_us = std::chrono::duration<double, std::micro>(t_rel0 - t_feed0).count();
        const double rel_us = std::chrono::duration<double, std::micro>(t_rel1 - t_rel0).count();
        if (feed_us > stat_feed_max_us) stat_feed_max_us = feed_us;
        if (rel_us > stat_rel_max_us) stat_rel_max_us = rel_us;
      }
      if (!whole) continue;

      BankInfo bi = as.info();
      if (log_stats) {
        stat_banks++;
        stat_late_sum += bi.late_us;
        stat_ship_sum += bi.ship_us;
        stat_end_sum += bi.end_us;
        stat_late_max = std::max(stat_late_max, bi.late_us);
        stat_ship_max = std::max(stat_ship_max, bi.ship_us);
        stat_end_max = std::max(stat_end_max, bi.end_us);
        if ((stat_banks & 1023u) == 0) {
          const auto now_st = clk::now();
          if (now_st - stat_t0 >= std::chrono::seconds(2)) {
            const double inv = 1.0 / static_cast<double>(stat_banks);
            std::fprintf(stderr,
                         "stream-stat: banks=%llu drops=+%llu skips=+%u strays=+%llu pulses=+%u mend=+%u | "
                         "late=%.1f/%.1f ship=%.1f/%.1f end=%.1f/%.1f | "
                         "max_us wait=%.0f feed=%.0f rel=%.0f gain=%.0f bank=%.0f (depth=%zu)\n",
                         static_cast<unsigned long long>(stat_banks),
                         static_cast<unsigned long long>(st.drops - stat_prev_drops),
                         st.skipped - static_cast<uint32_t>(stat_prev_skips),
                         static_cast<unsigned long long>(st.strays - stat_prev_strays),
                         as.rx_pulses() - stat_prev_pulses,
                         as.mended() - stat_prev_mended,
                         stat_late_sum * inv, stat_late_max,
                         stat_ship_sum * inv, stat_ship_max,
                         stat_end_sum * inv, stat_end_max,
                         stat_wait_max_us, stat_feed_max_us, stat_rel_max_us, stat_gain_max_us, stat_bank_max_us,
                         rd.depth());
            stat_banks = 0;
            stat_prev_drops = st.drops;
            stat_prev_skips = st.skipped;
            stat_prev_strays = st.strays;
            stat_prev_pulses = as.rx_pulses();
            stat_prev_mended = as.mended();
            stat_late_sum = stat_ship_sum = stat_end_sum = 0;
            stat_late_max = -1e9;
            stat_ship_max = 0;
            stat_end_max = -1e9;
            stat_wait_max_us = stat_feed_max_us = stat_rel_max_us = stat_gain_max_us = stat_bank_max_us = 0;
            stat_t0 = now_st;
          }
        }
      }
      bi.igi = bank_gain(bi.seq);
      const auto t_gain0 = log_stats ? clk::now() : clk::time_point{};
      if (live) live_gain(bi.seq);
      const auto t_bank0 = log_stats ? clk::now() : clk::time_point{};
      const bool cont = on_bank(as.bank(), bi);
      if (log_stats) {
        const auto t_bank1 = clk::now();
        const double gain_us = std::chrono::duration<double, std::micro>(t_bank0 - t_gain0).count();
        const double bank_us = std::chrono::duration<double, std::micro>(t_bank1 - t_bank0).count();
        if (gain_us > stat_gain_max_us) stat_gain_max_us = gain_us;
        if (bank_us > stat_bank_max_us) stat_bank_max_us = bank_us;
      }
      if (!cont) break;
    }
  } catch (const std::exception &e) {
    st.error = e.what();
  }

  st.wall_s = std::chrono::duration<double>(clk::now() - t0).count();
  mark(&Marks::stopping);
  try {
    cpu.halt();
  } catch (...) {
  }
  mark(&Marks::halted);
  rd.stop();
  mark(&Marks::cancelled);
  if (wedged) {
    try {
      host_unwedge(r);
      fpv_note_unwedge_pulse(1);
      std::fprintf(stderr,
                   "stream: host pulsed RX DMA (REG_CR 0x100 bits 1&3) to free wedged C2H; "
                   "on-chip unwedge for next run: %u us\n",
                   fpv_effective_unwedge_us(_s.superspeed()));
    } catch (...) {
    }
  }
  la.restore();
  if (rx) rx->restore();
  mark(&Marks::restored);
  return st;
}

}  // namespace wsdr
