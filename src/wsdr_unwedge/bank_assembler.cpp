// SPDX-License-Identifier: GPL-2.0-only
// Ported from Auburn/fpvDROID (GPL-2.0-only) and adapted to gilankpam/wifi-sdr StreamCfg/StreamStats.
#include "bank_assembler.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

#include "picture_hooks.h"

namespace wsdr {

namespace {
constexpr uint8_t kSentinel[8] = {0xE1, 0xF1, 0x47, 0x5E, 0xA5, 0xA5, 0xA5, 0xA5};
constexpr int kData = static_cast<int>(24 + Stream8822b::kChunk);
constexpr int kTrl = static_cast<int>(24 + Stream8822b::kTrailerPayload);
constexpr int kFull = 16384;
constexpr int kCut = 15360;
constexpr uint32_t kMaxSkips = 100000;
constexpr int32_t kPartMargin5 = 100;         // 20 us
constexpr int32_t kStampSane5 = 5 * 1000000;  // 1 s

inline uint32_t ts_pulses(const TrailerStamps &ts) { return ts.reserved[0]; }
inline uint32_t ts_taken5(const TrailerStamps &ts, int k) { return ts.reserved[1 + k]; }
inline bool has_taken5(const TrailerStamps &ts) {
  return (ts.reserved[1] | ts.reserved[2] | ts.reserved[3] | ts.reserved[4]) != 0;
}

bool stamps_sane(const TrailerStamps &ts) {
  const auto check = [&](uint32_t t5) {
    const int32_t since_due5 = static_cast<int32_t>(t5 - ts.target5);
    return since_due5 >= -kStampSane5 && since_due5 <= kStampSane5;
  };
  if (!check(ts.start5) || !check(ts.end5)) return false;
  if (has_taken5(ts)) {
    for (int k = 0; k < 3; k++) {
      if (!check(ts_taken5(ts, k))) return false;
    }
  }
  return true;
}

std::string hex12(const uint8_t *p) {
  char b[40];
  for (int i = 0; i < 12; i++)
    std::snprintf(b + 3 * i, 4, "%02x%s", p[i], i < 11 ? "." : "");
  return b;
}
}  // namespace

void BankAssembler::make_desc(uint8_t *d, size_t payload) {
  std::memset(d, 0, 24);
  d[0] = static_cast<uint8_t>(payload & 0xFF);
  d[1] = static_cast<uint8_t>((payload >> 8) & 0x3F);
  d[3] = 0x80;   // OWN
  d[11] = 0x10;  // C2H
}

uint8_t BankAssembler::synth_fill(int bank, size_t i) {
  uint32_t x = static_cast<uint32_t>(i) * 0x9E3779B1u ^ (bank ? 0x5bd1e995u : 0x1b873593u);
  x ^= x >> 15;
  x *= 0x2c1b3c6du;
  return static_cast<uint8_t>(x >> 24);
}

BankAssembler::BankAssembler(const StreamCfg &c, StreamStats &st)
    : _c(c),
      _st(st),
      _log_events(std::getenv("FPV_STREAM_LOG") != nullptr),
      _period5(512u << (c.la.rate_sel + c.clk_shift)),
      _guard5(c.guard_us * 5),
      _lost_limit(std::max<uint32_t>(8, kLostRunUs * 5 / _period5)),
      _bank(Stream8822b::kBankBytes),
      _mend(2 * kFull),
      _had(std::max<uint32_t>(64, kLostSpanUs * 5 / _period5)) {
  make_desc(_data_desc, Stream8822b::kChunk);
  make_desc(_trl_desc, Stream8822b::kTrailerPayload);
}

int32_t BankAssembler::adc_back5(size_t at) const {
  return static_cast<int32_t>(_period5) - _guard5 +
         static_cast<int32_t>(at * _period5 / Stream8822b::kBankBytes);
}

void BankAssembler::stray(const uint8_t *p, int n) {
  if (_log_events && _st.strays < 8) {
    char line[256];
    int pos = std::snprintf(line, sizeof line, "stream: stray bank %u part %d len %d:", _seq, _part, n);
    for (int i = 0; i < std::min(n, 24) && pos > 0 && static_cast<size_t>(pos + 4) < sizeof line; i++) {
      pos += std::snprintf(line + pos, sizeof line - static_cast<size_t>(pos), " %02x", p[i]);
    }
    std::fprintf(stderr, "%s\n", line);
  }
  _st.strays++;
  if (++_strays_here > Stream8822b::kMaxStrays) {
    throw std::runtime_error("framing: bank " + std::to_string(_seq) + ": more than " +
                             std::to_string(Stream8822b::kMaxStrays) + " strays");
  }
}

void BankAssembler::nothing_followed() {
  _held = false;
  stray(_mend.data(), kFull);
}

void BankAssembler::had(bool lost_bank) {
  if (_had_n == _had.size()) {
    _had_lost -= _had[_had_at];
  } else {
    _had_n++;
  }
  _had[_had_at] = lost_bank ? 1 : 0;
  _had_lost += lost_bank ? 1 : 0;
  if (++_had_at == _had.size()) _had_at = 0;
}

void BankAssembler::lost(uint32_t banks, const char *why) {
  _lost_run += banks;
  if (_lost_run > _lost_limit) {
    throw std::runtime_error("framing: bank " + std::to_string(_seq) + ": " + std::to_string(_lost_run) +
                             " banks lost in a row" + why);
  }
  for (uint32_t i = 0; i < banks; i++) had(true);
  if (_had_n == _had.size() && _had_lost * 100 > kLostShare * _had_n) {
    throw std::runtime_error("framing: bank " + std::to_string(_seq) + ": " + std::to_string(_had_lost) +
                             " of the last " + std::to_string(_had_n) + " banks lost" + why);
  }
}

void BankAssembler::mid_drop(const std::string &why) {
  if (!_c.drop_late) throw std::runtime_error("bank " + std::to_string(_seq) + ": " + why);
  lost(1);
  _mid_drops++;
  if (_drop_why.empty()) _drop_why = why;
  if (_log_events && (_mid_drops <= 4 || _mid_drops % 50 == 0)) {
    std::fprintf(stderr, "stream: bank %u %s, dropped (%u this run)\n", _seq, why.c_str(), _mid_drops);
  }
}

void BankAssembler::drop(const std::string &why) {
  if (_late) return;
  if (!_c.drop_late) throw std::runtime_error("bank " + std::to_string(_seq) + ": " + why);
  _late = true;
  if (_drop_why.empty()) _drop_why = why;
  if (_seq >= Stream8822b::kStartGraceBanks) {
    mid_drop(why);
  } else if (_start_late_skips++ < 4) {
    if (_log_events) std::fprintf(stderr, "stream: bank %u %s at the start of the run, dropped\n", _seq, why.c_str());
  }
}

void BankAssembler::drop_cut() {
  _cut++;
  drop("part " + std::to_string(_part) + " cut short");
}

bool BankAssembler::count_from(const TrailerStamps &ts, bool must) {
  const uint32_t pulses_total = ts_pulses(ts);
  const uint32_t jump = ts.seq - _seq;
  const uint32_t skips = ts.skipped - _st.skipped;
  const uint32_t pulses = pulses_total - _rx_pulses;

  enum class Is { Off, InStep, Skipped, Ahead, Before } is = Is::Off;
  if (skips <= kMaxSkips && pulses <= kMaxSkips) {
    if (jump == 0) {
      is = Is::InStep;
    } else if (_c.drop_late && jump == skips) {
      is = Is::Skipped;
    } else if (_c.drop_late && jump <= kMaxResync) {
      is = Is::Ahead;
    } else if (_c.drop_late && _untrailed && ts.seq + 1 == _seq) {
      is = Is::Before;
    }
  }

  if (is == Is::Off) {
    if (!must) return false;
    if (jump) {
      throw std::runtime_error("trailer seq " + std::to_string(ts.seq) + " != " + std::to_string(_seq));
    }
    throw std::runtime_error("trailer of bank " + std::to_string(_seq) + ": skipped " + std::to_string(ts.skipped) +
                             " after " + std::to_string(_st.skipped) + ", pulses " + std::to_string(pulses_total) +
                             " after " + std::to_string(_rx_pulses));
  }

  if (is == Is::Skipped || is == Is::Ahead) {
    const std::string reason =
        is == Is::Skipped ? "skipped by the chip (too late)" : "went by unseen (resync)";
    for (uint32_t i = 0; i < jump; i++) {
      _st.drops++;
      if (_c.on_drop) _c.on_drop(_seq + i, reason);
    }
  }

  if (is == Is::Skipped) {
    if (_log_events && (ts.skipped <= 8 || ts.skipped % 500 < jump)) {
      std::fprintf(stderr, "stream: bank %u: the chip skipped %u bank(s) it was too late for (%u this run)\n",
                   ts.seq, jump, ts.skipped);
    }
    _seq = ts.seq;
  } else if (is == Is::Ahead) {
    _resyncs++;
    if (_log_events && (_resyncs <= 4 || _resyncs % 50 == 0)) {
      std::fprintf(stderr, "stream: bank %u: the count was at %u, %u bank(s) went by unseen (%u slips this run)\n",
                   ts.seq, _seq, jump, _resyncs);
    }
    _seq = ts.seq;
    lost(jump);
    drop("put together across unseen banks");
  } else if (is == Is::Before) {
    if (_late) {
      if (_seq < Stream8822b::kStartGraceBanks && _start_late_skips > 0) _start_late_skips--;
      else if (_seq >= Stream8822b::kStartGraceBanks && _mid_drops > 0) _mid_drops--;
    }
    _seq = ts.seq;
    _late = true;
    _counted = true;
  }

  if (_untrailed) drop("began without a trailer before it");

  _st.skipped = ts.skipped;
  if (pulses) {
    if (_log_events && (pulses_total <= 3 || pulses_total % 200 == 0)) {
      std::fprintf(stderr,
                   "stream: bank %u: the chip pulsed its RX DMA to free a stuck packet (%u this run, "
                   "%u packets mended), bank ended %.0f us after due\n",
                   _seq, pulses_total, _mended, static_cast<int32_t>(ts.end5 - ts.target5) / 5.0);
    }
    fpv_note_unwedge_pulse(pulses);
    _rx_pulses = pulses_total;
  }
  return true;
}

bool BankAssembler::trailer(const uint8_t *pkt) {
  std::memcpy(_bank.data(), pkt + 24, Stream8822b::kPrefix);
  TrailerStamps ts;
  std::memcpy(&ts, pkt + 24 + Stream8822b::kPrefix, sizeof ts);
  count_from(ts, true);

  if (!stamps_sane(ts)) {
    if (_bogus_stamps++ < 8 || _bogus_stamps % 100 == 0) {
      if (_log_events) {
        std::fprintf(stderr,
                     "stream: bank %u: bogus trailer stamp, dropped (%u this run): due %08x, start %08x, end %08x\n",
                     _seq, _bogus_stamps, ts.target5, ts.start5, ts.end5);
      }
    }
    if (!_c.drop_late) throw std::runtime_error("bank " + std::to_string(_seq) + ": bogus trailer stamp");
    if (!_late) {
      _late = true;
      _drop_why = "bogus trailer stamp";
      if (_seq >= Stream8822b::kStartGraceBanks) lost(1, ", the last for a bogus trailer stamp");
    }
    return end_bank();
  }

  const int32_t end5 = static_cast<int32_t>(ts.end5 - ts.target5);
  _bi.late_us = static_cast<int32_t>(ts.start5 - ts.target5) / 5.0;
  _bi.ship_us = static_cast<int32_t>(ts.end5 - ts.start5) / 5.0;
  _bi.end_us = end5 / 5.0;

  std::string late_why;
  if (has_taken5(ts)) {
    for (int k = 0; k < 4 && late_why.empty(); k++) {
      const uint32_t start_k = k == 0 ? ts.start5 : ts_taken5(ts, k - 1);
      const int32_t at5 = static_cast<int32_t>(start_k - ts.target5);
      if (at5 > adc_back5(chunk_off(k) - 24) - kPartMargin5) {
        late_why = "part " + std::to_string(k) + " started " + std::to_string(at5 / 5) + " us after due";
      }
    }
    if (late_why.empty() && end5 > adc_back5(Stream8822b::kBankBytes) - kPartMargin5) {
      late_why = "ended " + std::to_string(static_cast<int>(_bi.end_us)) + " us after due";
    }
  } else {
    const int32_t budget5 = static_cast<int32_t>(_period5) - _guard5;
    if (end5 > budget5) {
      late_why = "ended " + std::to_string(static_cast<int>(_bi.end_us)) + " us after due";
    }
  }

  if (!_c.gapped && !late_why.empty()) {
    if (!_c.drop_late) throw std::runtime_error("deadline: bank " + std::to_string(_seq) + " " + late_why);
    if (_seq < Stream8822b::kStartGraceBanks) {
      _late = true;
      if (_drop_why.empty()) _drop_why = late_why;
      if (_start_late_skips++ < 4) {
        if (_log_events) std::fprintf(stderr, "stream: bank %u %s at the start of the run, dropped\n", _seq, late_why.c_str());
      }
    } else if (!_late) {
      mid_drop(late_why);
      _late = true;
    }
  }

  return end_bank();
}

bool BankAssembler::end_bank() {
  const int b = _c.gapped ? 0 : static_cast<int>(_seq & 1);
  const bool whole = !_late;
  if (whole) {
    _bi.seq = _seq;
    _bi.bank = b;
    const uint8_t *tail = _bank.data() + Stream8822b::kBankBytes - 8;
    if (_c.synthetic) {
      for (size_t i = 0; i < Stream8822b::kBankBytes - 8 && !_bi.pattern_bad; i++) {
        bool win = false;
        for (int k = 0; k < 4; k++) win |= i >= chunk_off(k) - 24 && i < chunk_off(k);
        _bi.pattern_bad = !win && _bank[i] != synth_fill(b, i);
      }
    } else if (_seen[b]) {
      for (int k = 0; k < 4; k++)
        _bi.stale |= std::memcmp(_bank.data() + chunk_off(k) - 24, _data_desc, 12) == 0;
      _bi.stale |= std::memcmp(tail, kSentinel, 8) == 0;
    }
    _st.banks++;
    _st.stale += _bi.stale;
    _st.pattern_bad += _bi.pattern_bad;
    _st.late_max_us = std::max(_st.late_max_us, _bi.late_us);
    _st.ship_max_us = std::max(_st.ship_max_us, _bi.ship_us);
    _st.end_max_us = std::max(_st.end_max_us, _bi.end_us);
    _out = _bi;
    _lost_run = 0;
    had(false);
  } else if (!_counted) {
    _st.drops++;
    if (_c.on_drop) _c.on_drop(_seq, _drop_why.empty() ? "dropped" : _drop_why);
  }
  _seen[b] = true;
  _seq++;
  _part = 0;
  _late = false;
  _counted = false;
  _untrailed = false;
  _drop_why.clear();
  _strays_here = 0;
  _bi = BankInfo{};
  return whole;
}

bool BankAssembler::feed(const uint8_t *data, int len) {
  if (_held) {
    _held = false;
    const int k = len + 8;
    if (k >= 1024 && k <= kCut && k % 1024 == 0 && std::memcmp(_mend.data() + k, _data_desc, 12) == 0) {
      std::memcpy(_mend.data() + kFull, data, static_cast<size_t>(len));
      if (k != kCut || _part == 3 ||
          std::memcmp(_mend.data(), _mend.data() + k, static_cast<size_t>(kFull - k)) == 0) {
        _mended++;
        if (k != 8192 && (++_odd_k <= 4 || _odd_k % 50 == 0)) {
          if (_log_events) {
            std::fprintf(stderr,
                         "stream: bank %u part %d: packet came with its first %d bytes twice, mended (%u such this run)\n",
                         _seq, _part, k, _odd_k);
          }
        }
      } else {
        drop_cut();
        _part++;
      }
      if (_part < 4) {
        std::memcpy(_bank.data() + chunk_off(_part), _mend.data() + k + 24, Stream8822b::kChunk);
        _part++;
      }
      return false;
    }
    stray(_mend.data(), kFull);
  }

  const int before = len - kTrl;
  const bool tail = before >= 1024 && before % 1024 == 0 && std::memcmp(data + before, _trl_desc, 12) == 0;
  const bool c2h = len >= 24 && (data[11] & 0x10);
  if (!tail && (!c2h || (len != kData && len != kTrl && len != kFull))) {
    stray(data, len);
    return false;
  }

  if (tail) {
    if (_part < 4 && std::memcmp(data, _data_desc, 12) == 0) {
      drop_cut();
    } else {
      stray(data, before);
      drop("came with " + std::to_string(before) + " bytes before its trailer");
    }
    return trailer(data + before);
  }

  const bool is_trailer = len == kTrl && std::memcmp(data, _trl_desc, 12) == 0;
  if (_part < 4 && is_trailer) {
    if (!_c.drop_late) {
      throw std::runtime_error("framing: bank " + std::to_string(_seq) + " part " + std::to_string(_part) +
                               " early trailer");
    }
    const bool at_start = _seq < Stream8822b::kStartGraceBanks;
    TrailerStamps ts;
    std::memcpy(&ts, data + 24 + Stream8822b::kPrefix, sizeof ts);
    const bool placed = count_from(ts, false);
    if (_counted) {
      // Trailer of the previous bank, already counted.
    } else if (at_start) {
      if (_drop_why.empty()) _drop_why = "short (" + std::to_string(_part) + " of 4 parts)";
      if (_start_late_skips++ < 4) {
        if (_log_events) std::fprintf(stderr, "stream: bank %u short (%d of 4 parts) at the start of the run, dropped\n", _seq, _part);
      }
    } else if (!_late) {
      mid_drop("short (" + std::to_string(_part) + " of 4 parts)");
    }
    _late = true;
    end_bank();
    if (!placed) {
      _resyncs++;
      if (_log_events && (_resyncs <= 4 || _resyncs % 50 == 0)) {
        std::fprintf(stderr,
                     "stream: bank %u: short bank trailer numbered %u did not match count (%u slips this run)\n",
                     _seq - 1, ts.seq, _resyncs);
      }
      _untrailed = true;
    }
    return false;
  }

  if (_part >= 1 && len == kData && std::memcmp(data, _data_desc, 12) == 0 &&
      std::memcmp(data + 24, _bank.data() + chunk_off(_part - 1), Stream8822b::kChunk) == 0) {
    if (++_again <= 4 || _again % 50 == 0) {
      if (_log_events) {
        std::fprintf(stderr, "stream: bank %u part %d: duplicate data packet skipped (%u such this run)\n", _seq, _part,
                     _again);
      }
    }
    stray(data, len);
    return false;
  }

  if (_part == 4) {
    if (is_trailer) return trailer(data);
    if (!_c.drop_late || (len != kData && len != kFull)) {
      throw std::runtime_error("framing: bank " + std::to_string(_seq) + " part 4 len " + std::to_string(len) +
                               " desc " + hex12(data));
    }
    drop("ended without its trailer");
    _resyncs++;
    end_bank();
    _untrailed = true;
  }

  if (len == kFull) {
    std::memcpy(_mend.data(), data, kFull);
    _held = true;
    return false;
  }

  if (len != kData || std::memcmp(data, _data_desc, 12) != 0) {
    if (!_c.drop_late || len != kData || _seq < Stream8822b::kStartGraceBanks) {
      throw std::runtime_error("framing: bank " + std::to_string(_seq) + " part " + std::to_string(_part) + " len " +
                               std::to_string(len) + " desc " + hex12(data));
    }
    if (!_late) mid_drop("part " + std::to_string(_part) + " overwritten (" + hex12(data) + ")");
    _late = true;
  }
  std::memcpy(_bank.data() + chunk_off(_part), data + 24, Stream8822b::kChunk);
  _part++;
  return false;
}

}  // namespace wsdr
