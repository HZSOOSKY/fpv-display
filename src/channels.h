// SPDX-License-Identifier: GPL-2.0-only
// Standard 5.8 GHz FPV band & channel table (A / B / E / F / R / L, 48 channels).
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <string>

namespace fpv {

struct Band {
  char code;
  const char *label;
  std::array<int, 8> mhz;
};

inline constexpr std::array<Band, 6> kBands{{
    {'R', "Raceband", {5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917}},
    {'F', "Fatshark", {5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880}},
    {'E', "Band E",   {5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945}},
    {'B', "Band B",   {5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866}},
    {'A', "Band A",   {5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725}},
    {'L', "Lowband",  {5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621}},
}};

struct ChannelRef {
  int band = 0;  // index into kBands
  int ch = 0;    // 0..7 (displayed as 1..8)

  double mhz() const { return static_cast<double>(kBands[band].mhz[ch]); }
  std::string name() const {
    return std::string(1, kBands[band].code) + std::to_string(ch + 1);
  }
};

// Parse either a channel name ("R4", "f3", "L1") or a frequency in MHz ("5780", "5769.0").
inline bool parse_channel_or_mhz(const std::string &arg, double &out_mhz, ChannelRef *out_ref = nullptr) {
  if (arg.empty()) return false;
  const char c0 = static_cast<char>(std::toupper(static_cast<unsigned char>(arg[0])));
  if (arg.size() == 2 && arg[1] >= '1' && arg[1] <= '8') {
    for (int b = 0; b < static_cast<int>(kBands.size()); b++) {
      if (kBands[b].code == c0) {
        const int idx = arg[1] - '1';
        out_mhz = static_cast<double>(kBands[b].mhz[idx]);
        if (out_ref) *out_ref = {b, idx};
        return true;
      }
    }
  }
  char *end = nullptr;
  const double v = std::strtod(arg.c_str(), &end);
  if (end == arg.c_str() || *end != '\0') return false;
  if (v < 5080.0 || v > 6165.0) return false;
  out_mhz = v;
  if (out_ref) {
    // Snap helper reference to nearest standard channel for Up/Down stepping.
    double best_d = 1e9;
    for (int b = 0; b < static_cast<int>(kBands.size()); b++) {
      for (int i = 0; i < 8; i++) {
        const double d = std::fabs(v - kBands[b].mhz[i]);
        if (d < best_d) {
          best_d = d;
          *out_ref = {b, i};
        }
      }
    }
  }
  return true;
}

inline ChannelRef nearest_channel_ref(double mhz) {
  ChannelRef best{0, 0};
  double best_d = 1e9;
  for (int b = 0; b < static_cast<int>(kBands.size()); b++) {
    for (int i = 0; i < 8; i++) {
      const double d = std::fabs(mhz - kBands[b].mhz[i]);
      if (d < best_d) {
        best_d = d;
        best = {b, i};
      }
    }
  }
  return best;
}

}  // namespace fpv
