// SPDX-License-Identifier: GPL-2.0-only
#include "config.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fpv {
namespace {

std::string trim(const std::string &s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) a++;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
  return s.substr(a, b - a);
}

bool parse_bool(const std::string &v, bool def) {
  if (v == "1" || v == "true" || v == "yes" || v == "on") return true;
  if (v == "0" || v == "false" || v == "no" || v == "off") return false;
  return def;
}

}  // namespace

bool load_user_config(const std::string &path, UserConfig &out) {
  std::ifstream in(path);
  if (!in.is_open()) return false;

  std::string line;
  while (std::getline(in, line)) {
    const std::string t = trim(line);
    if (t.empty() || t[0] == '#' || t[0] == ';') continue;
    const size_t eq = t.find('=');
    if (eq == std::string::npos) continue;
    const std::string k = trim(t.substr(0, eq));
    const std::string v = trim(t.substr(eq + 1));

    if (k == "last_mhz") {
      const double mhz = std::atof(v.c_str());
      if (mhz >= 5080.0 && mhz <= 6165.0) {
        out.last_mhz = mhz;
        out.has_last_channel = true;
      }
    } else if (k == "last_kind") {
      if (v == "analog" || v == "hdzero") out.last_kind = v;
    } else if (k == "diversity") {
      if (v == "one" || v == "combine" || v == "best") out.diversity = v;
    } else if (k == "comb") {
      out.comb = parse_bool(v, out.comb);
    } else if (k == "smooth_lines") {
      out.smooth_lines = parse_bool(v, out.smooth_lines);
    } else if (k == "undc") {
      out.undc = parse_bool(v, out.undc);
    } else if (k == "strips") {
      out.strips = parse_bool(v, out.strips);
    } else if (k == "rate_msps") {
      const int r = std::atoi(v.c_str());
      if (r == 20 || r == 40) out.rate_msps = r;
    } else if (k == "gain_auto") {
      out.gain_auto = parse_bool(v, out.gain_auto);
    } else if (k == "gain_db") {
      out.gain_db = std::clamp(std::atof(v.c_str()), 0.0, 49.0);
    } else if (k == "hud_visible") {
      out.hud_visible = parse_bool(v, out.hud_visible);
    }
  }
  return true;
}

bool save_user_config(const std::string &path, const UserConfig &cfg) {
  std::error_code ec;
  const std::filesystem::path fsp(path);
  if (fsp.has_parent_path()) std::filesystem::create_directories(fsp.parent_path(), ec);

  std::ofstream out(path, std::ios::trunc);
  if (!out.is_open()) return false;

  out << "# fpv-display user preferences\n";
  if (cfg.has_last_channel) out << "last_mhz=" << cfg.last_mhz << "\n";
  out << "last_kind=" << cfg.last_kind << "\n";
  out << "diversity=" << cfg.diversity << "\n";
  out << "comb=" << (cfg.comb ? 1 : 0) << "\n";
  out << "smooth_lines=" << (cfg.smooth_lines ? 1 : 0) << "\n";
  out << "undc=" << (cfg.undc ? 1 : 0) << "\n";
  out << "strips=" << (cfg.strips ? 1 : 0) << "\n";
  out << "rate_msps=" << cfg.rate_msps << "\n";
  out << "gain_auto=" << (cfg.gain_auto ? 1 : 0) << "\n";
  out << "gain_db=" << cfg.gain_db << "\n";
  out << "hud_visible=" << (cfg.hud_visible ? 1 : 0) << "\n";
  return out.good();
}

}  // namespace fpv
