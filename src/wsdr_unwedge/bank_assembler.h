// SPDX-License-Identifier: GPL-2.0-only
// Framing and C2H-unwedge packet reassembly for RTL8822B continuous LA streaming.
// Ported from Auburn/fpvDROID (GPL-2.0-only) and adapted to gilankpam/wifi-sdr StreamCfg/StreamStats.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "stream88xx.h"

namespace wsdr {

// Stateful bulk-IN transfer framer for Stream8822b::run, separated from libusb/hardware so it can be
// unit-tested directly against real and synthetic transfer sequences.
//
// In addition to standard 4 data packets + trailer framing, BankAssembler handles:
//  - Reassembly of packets freed in place by the on-chip RX-DMA unwedge pulse (a 16384-byte transfer
//    containing K*1024 prepended bytes followed by a (K - 8)-byte remainder transfer), delivering
//    the bank whole with zero lost samples and zero restarts.
//  - Cut-short packets (K = 15360 with non-matching start) and trailers appended after K*1024 bytes,
//    dropping only the affected bank while keeping sequence numbers in step.
//  - Byte-for-byte duplicate data packets caused by a pulse firing as a packet completes.
//  - Per-part lateness deadlines using TrailerStamps taken5 timestamps + bogus-stamp filtering.
//  - Short banks, missing trailers, chip-skipped banks, and resyncing up to kMaxResync banks ahead.
class BankAssembler {
public:
  static constexpr uint32_t kMaxResync = 64;
  static constexpr uint32_t kLostRunUs = 50000;
  static constexpr uint32_t kLostSpanUs = 200000;
  static constexpr uint32_t kLostShare = 90;

  BankAssembler(const StreamCfg &c, StreamStats &st);

  // Feed one completed bulk-IN transfer. Returns true when a complete, valid bank is ready at bank()/info().
  // Throws std::runtime_error on unrecoverable framing errors or sustained loss (>kLostRunUs / >kLostShare%).
  bool feed(const uint8_t *data, int len);

  // True when a 16384-byte transfer is buffered waiting for the follow-up (K - 8)-byte transfer.
  bool holding() const { return _held; }
  // Called if a timeout occurs while holding() is true: treats the buffered transfer as a stray.
  void nothing_followed();

  const uint8_t *bank() const { return _bank.data(); }
  const BankInfo &info() const { return _out; }
  uint32_t seq() const { return _seq; }
  int part() const { return _part; }

  // Extra unwedge / framing recovery telemetry for diagnostics and unit tests.
  unsigned rx_pulses() const { return _rx_pulses; }
  unsigned mended() const { return _mended; }
  unsigned cut() const { return _cut; }
  unsigned resyncs() const { return _resyncs; }
  unsigned bogus_stamps() const { return _bogus_stamps; }
  unsigned duplicates() const { return _again; }

  // Shared helpers (also used by Stream8822b::run and unit tests).
  static size_t chunk_off(int k) { return Stream8822b::kPrefix + static_cast<size_t>(k) * Stream8822b::kChunk; }
  static void make_desc(uint8_t *d, size_t payload);
  static uint8_t synth_fill(int bank, size_t i);

private:
  int32_t adc_back5(size_t at) const;
  void stray(const uint8_t *p, int n);
  void had(bool lost);
  void lost(uint32_t banks, const char *why = "");
  void mid_drop(const std::string &why);
  void drop(const std::string &why);
  void drop_cut();
  bool count_from(const TrailerStamps &ts, bool must);
  bool trailer(const uint8_t *pkt);
  bool end_bank();

  const StreamCfg &_c;
  StreamStats &_st;
  const bool _log_events;
  const uint32_t _period5;
  const int32_t _guard5;
  const uint32_t _lost_limit;
  uint8_t _data_desc[24]{};
  uint8_t _trl_desc[24]{};
  std::vector<uint8_t> _bank;
  std::vector<uint8_t> _mend;
  BankInfo _bi{};
  BankInfo _out{};
  uint32_t _seq = 0;
  int _part = 0;
  bool _late = false;
  bool _held = false;
  bool _untrailed = false;
  bool _counted = false;
  bool _seen[2] = {false, false};
  std::string _drop_why;
  unsigned _strays_here = 0;
  unsigned _odd_k = 0;
  unsigned _again = 0;
  unsigned _rx_pulses = 0;
  unsigned _mended = 0;
  unsigned _cut = 0;
  unsigned _resyncs = 0;
  unsigned _bogus_stamps = 0;
  unsigned _start_late_skips = 0;
  unsigned _mid_drops = 0;
  uint32_t _lost_run = 0;
  std::vector<uint8_t> _had;
  uint32_t _had_at = 0;
  uint32_t _had_n = 0;
  uint32_t _had_lost = 0;
};

}  // namespace wsdr
