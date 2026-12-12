// SPDX-License-Identifier: GPL-2.0-only
// SDL3 OSD / HUD overlay renderer using SDL3's built-in bitmap font (zero external font assets).
#pragma once

#include <SDL3/SDL.h>
#include <string>
#include <vector>

#include "radio.h"
#include "status_parse.h"

namespace fpv {

struct HudState {
  bool visible = true;
  bool opening = true;
  std::string open_error;
  std::string toast;
  uint64_t toast_until_ms = 0;
  kp::Diversity diversity = kp::Diversity::Combine;
  bool comb = true;
  bool smooth_lines = true;
  bool undc = true;
  bool strips = true;
  int rate_msps = 40;
  kp::Kind manual_kind = kp::Kind::Analog;
  double manual_mhz = 5769.0;
  std::string manual_ch_name = "R4";
  bool has_video_frame = false;
  int frame_w = 0;
  int frame_h = 0;
  bool dvr_recording = false;
  double dvr_elapsed_s = 0.0;
  RadioStatus status;
  std::vector<kp::Pilot> pilots;
};

void render_hud(SDL_Renderer *renderer, int logical_w, int logical_h, float dpi_scale, const HudState &hud,
                uint64_t now_ms);

}  // namespace fpv
