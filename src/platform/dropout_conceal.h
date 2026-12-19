// SPDX-License-Identifier: GPL-2.0-only
// Line-delay analog FM dropout concealer for isolated USB bank drops (1..12 banks).
// Replaces zero-filled USB gap banks with an even-line-delayed slice (4*T or 10*T, preserving
// both hsync phase and NTSC chroma subcarrier phase) while keeping DcRestore / Combiner / NCO
// state untouched during the dropout. Real RF noise/signal-loss banks are non-zero and bypass this.
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "video.h"

namespace fpv {

class DropoutConcealer {
 public:
  static constexpr size_t kRingSize = 32768;  // 1.64 ms at 20 MS/s (~25.8 NTSC lines)
  static constexpr size_t kRingMask = kRingSize - 1;
  static constexpr unsigned kMaxConsecutiveBanks = 24;  // ~4.9 ms at 40 MS/s

  static bool is_zero_bank(const std::vector<uint8_t> &raw) {
    if (raw.size() < 256) return false;
    const auto check_64 = [&](size_t off) {
      const uint8_t *p = raw.data() + off;
      uint8_t acc = 0;
      for (size_t i = 0; i < 64; i++) acc |= p[i];
      return acc == 0;
    };
    return check_64(0) && check_64(raw.size() / 2) && check_64(raw.size() - 64);
  }

  void reset() {
    _wpos = 0;
    _have = 0;
    _gap_run = 0;
    _fe_ptr = nullptr;
    _last_gen = ~0u;
    _concealed_banks = 0;
  }

  void sync_stream(const void *fe_ptr, uint32_t gen) {
    if (fe_ptr != _fe_ptr || gen != _last_gen) {
      _wpos = 0;
      _have = 0;
      _gap_run = 0;
      _fe_ptr = fe_ptr;
      _last_gen = gen;
    }
  }

  void push_clean(const std::vector<float> &d) {
    _gap_run = 0;
    append_ring(d);
  }

  bool try_conceal(const kp::DecoderStats &st, double fs_demod, double fs_in, size_t raw_bytes,
                   std::vector<float> &out) {
    static const bool disabled = (std::getenv("FPV_NO_CONCEAL") != nullptr);
    if (disabled) return false;
    if (++_gap_run > kMaxConsecutiveBanks) return false;
    if (st.acquiring || st.lock_recent < 0.5f || st.line_us < 55.0 || st.line_us > 72.0) return false;
    const size_t ns = raw_bytes / 8;
    const size_t out_n = (fs_in >= 40e6) ? (ns / 2) : ns;
    if (out_n == 0 || out_n > kRingSize / 2) return false;

    const double T = st.line_us * 1e-6 * fs_demod;
    if (T < 100.0) return false;

    // Choose the smallest even multiple of T >= out_n (NTSC subcarrier alternates 180 deg per line,
    // so an even line offset preserves both hsync and chroma burst phase; PAL 4*T also stays aligned).
    int mult = static_cast<int>(std::ceil(static_cast<double>(out_n) / T));
    if (mult < 4) mult = 4;
    if (mult & 1) mult++;
    double lag_f = static_cast<double>(mult) * T;
    size_t lag = static_cast<size_t>(std::floor(lag_f));
    if (_have < lag + 18 || lag + 2 >= kRingSize) return false;

    // Avoid replaying a VSync broad-pulse stretch into active video lines: if >30% of the chosen
    // slice sits below sync threshold, step back another 6 lines (still an even multiple of T).
    const float thr = 0.5f * (st.tip + st.blank);
    auto looks_like_vsync = [&](size_t l) {
      size_t below = 0;
      const size_t start = (_wpos - l) & kRingMask;
      for (size_t i = 0; i < out_n; i += 8) {
        if (st.sign * _ring[(start + i) & kRingMask] < thr) below++;
      }
      return below * 10 > (out_n / 8) * 3;
    };
    if (looks_like_vsync(lag)) {
      const double alt_f = static_cast<double>(mult + 6) * T;
      const size_t alt = static_cast<size_t>(std::floor(alt_f));
      if (_have >= alt + 18 && alt + 2 < kRingSize && !looks_like_vsync(alt)) {
        lag_f = alt_f;
        lag = alt;
      }
    }

    // Fractional linear interpolation preserves sub-sample hsync and 3.58 MHz chroma burst phase.
    const float frac = static_cast<float>(lag_f - static_cast<double>(lag));
    const float inv_frac = 1.0f - frac;
    out.resize(out_n);
    const size_t start = (_wpos - lag) & kRingMask;
    for (size_t i = 0; i < out_n; i++) {
      const size_t idx0 = (start + i) & kRingMask;
      const size_t idx1 = (idx0 - 1) & kRingMask;
      out[i] = inv_frac * _ring[idx0] + frac * _ring[idx1];
    }
    append_ring(out);
    _concealed_banks++;
    return true;
  }

  uint64_t concealed_banks() const { return _concealed_banks; }

 private:
  void append_ring(const std::vector<float> &d) {
    for (float v : d) {
      _ring[_wpos] = v;
      _wpos = (_wpos + 1) & kRingMask;
    }
    _have = std::min(_have + d.size(), kRingSize);
  }

  std::vector<float> _ring = std::vector<float>(kRingSize, 0.f);
  size_t _wpos = 0;
  size_t _have = 0;
  unsigned _gap_run = 0;
  const void *_fe_ptr = nullptr;
  uint32_t _last_gen = ~0u;
  uint64_t _concealed_banks = 0;
};

}  // namespace fpv
