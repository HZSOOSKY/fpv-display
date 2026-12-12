// SPDX-License-Identifier: GPL-2.0-only
#include "status_parse.h"

#include <cctype>
#include <cstdlib>

namespace fpv {
namespace {

size_t find_key(const std::string &s, const std::string &key, size_t from = 0, size_t limit = std::string::npos) {
  const std::string needle = "\"" + key + "\":";
  const size_t pos = s.find(needle, from);
  if (pos == std::string::npos || pos >= limit) return std::string::npos;
  return pos + needle.size();
}

// Find matching '}' for an object starting at '{'.
size_t find_object_end(const std::string &s, size_t open_brace) {
  if (open_brace >= s.size() || s[open_brace] != '{') return open_brace;
  int depth = 0;
  bool in_str = false;
  for (size_t i = open_brace; i < s.size(); i++) {
    const char c = s[i];
    if (in_str) {
      if (c == '\\' && i + 1 < s.size()) {
        i++;
      } else if (c == '"') {
        in_str = false;
      }
      continue;
    }
    if (c == '"') in_str = true;
    else if (c == '{') depth++;
    else if (c == '}') {
      depth--;
      if (depth == 0) return i + 1;
    }
  }
  return s.size();
}

bool get_bool(const std::string &s, const std::string &key, bool def, size_t from = 0, size_t lim = std::string::npos) {
  const size_t p = find_key(s, key, from, lim);
  if (p == std::string::npos) return def;
  if (s.compare(p, 4, "true") == 0) return true;
  if (s.compare(p, 5, "false") == 0) return false;
  return def;
}

double get_num(const std::string &s, const std::string &key, double def, size_t from = 0, size_t lim = std::string::npos) {
  const size_t p = find_key(s, key, from, lim);
  if (p == std::string::npos) return def;
  char *end = nullptr;
  const double v = std::strtod(s.c_str() + p, &end);
  return end == s.c_str() + p ? def : v;
}

std::string get_str(const std::string &s, const std::string &key, size_t from = 0, size_t lim = std::string::npos) {
  const size_t p = find_key(s, key, from, lim);
  if (p == std::string::npos || p >= s.size() || s[p] != '"') return {};
  std::string out;
  for (size_t i = p + 1; i < s.size() && i < lim; i++) {
    if (s[i] == '\\' && i + 1 < s.size()) {
      out.push_back(s[++i]);
    } else if (s[i] == '"') {
      break;
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

}  // namespace

RadioStatus parse_radio_status(const std::string &j) {
  RadioStatus st;
  if (j.empty()) return st;

  st.open = get_bool(j, "open", false);
  st.usb3 = get_bool(j, "usb3", false);
  st.chip = get_str(j, "chip");
  st.rx_state = get_str(j, "rx_state");
  st.rx_error = get_str(j, "rx_error");
  st.last_fault = get_str(j, "last_fault");
  st.mode = get_str(j, "mode");
  if (st.mode.empty()) st.mode = "idle";

  st.watch_hz = get_num(j, "watch_hz", 0);
  st.watch_kind = get_str(j, "watch_kind");
  if (st.watch_kind.empty()) st.watch_kind = "analog";

  st.gain_db = get_num(j, "gain_db", -1);
  st.gain_auto = get_bool(j, "gain_auto", true);
  st.antennas = static_cast<int>(get_num(j, "antennas", 1));
  st.ant_active = static_cast<int>(get_num(j, "ant_active", -1));
  st.watch_msps = get_num(j, "watch_msps", 0);
  st.fallback = get_bool(j, "fallback", false);
  st.restarts = static_cast<uint64_t>(get_num(j, "restarts", 0));
  st.reopens = static_cast<uint64_t>(get_num(j, "reopens", 0));
  st.scan_step = static_cast<int>(get_num(j, "scan_step", 0));
  st.scan_steps = static_cast<int>(get_num(j, "scan_steps", 0));

  st.snr_db = get_num(j, "snr_db", -1);
  st.hdz_format = get_str(j, "hdz_format");
  st.hdz_decoded = get_bool(j, "hdz_decoded", true);
  st.aspect = get_str(j, "aspect");

  // Parse "ant_snr_db":[a,b]
  if (const size_t ap = find_key(j, "ant_snr_db"); ap != std::string::npos && ap < j.size() && j[ap] == '[') {
    char *e1 = nullptr;
    const double a = std::strtod(j.c_str() + ap + 1, &e1);
    if (e1 && *e1 == ',') {
      char *e2 = nullptr;
      const double b = std::strtod(e1 + 1, &e2);
      if (e2 != e1 + 1) {
        st.have_ant_snr = true;
        st.ant_snr_a = a;
        st.ant_snr_b = b;
      }
    }
  }

  // Nested "watch":{...}
  if (const size_t wp = find_key(j, "watch"); wp != std::string::npos && wp < j.size() && j[wp] == '{') {
    const size_t we = find_object_end(j, wp);
    st.watch_name = get_str(j, "name", wp, we);
    st.watch_locked = get_bool(j, "locked", false, wp, we);
    st.watch_fps = get_num(j, "fps", 0, wp, we);
    st.watch_bars = static_cast<int>(get_num(j, "bars", 0, wp, we));
    st.watch_latency_ms = get_num(j, "latency_ms", 0, wp, we);
    st.watch_load = get_num(j, "load", 0, wp, we);
    st.watch_dropped = static_cast<uint64_t>(get_num(j, "dropped", 0, wp, we));
    st.watch_usb = get_str(j, "usb", wp, we);
  }

  // Nested "video":{...}
  if (const size_t vp = find_key(j, "video"); vp != std::string::npos && vp < j.size() && j[vp] == '{') {
    const size_t ve = find_object_end(j, vp);
    st.std_name = get_str(j, "std", vp, ve);
    st.colour = get_bool(j, "colour", false, vp, ve);
    st.holding = get_bool(j, "holding", false, vp, ve);
  }

  return st;
}

}  // namespace fpv
