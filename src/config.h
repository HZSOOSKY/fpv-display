// SPDX-License-Identifier: GPL-2.0-only
// Persistent user configuration (simple key=value INI file).
#pragma once

#include <string>

namespace fpv {

struct UserConfig {
  bool has_last_channel = false;
  double last_mhz = 5769.0;
  std::string last_kind = "analog";  // "analog" | "hdzero"
  std::string diversity = "combine"; // "one" | "combine" | "best"
  bool comb = true;
  bool smooth_lines = true;
  bool undc = true;
  bool strips = true;
  int rate_msps = 40;
  bool gain_auto = true;
  double gain_db = 15.0;
  bool hud_visible = true;
};

bool load_user_config(const std::string &path, UserConfig &out);
bool save_user_config(const std::string &path, const UserConfig &cfg);

}  // namespace fpv
