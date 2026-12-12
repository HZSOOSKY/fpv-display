// SPDX-License-Identifier: GPL-2.0-only
// SDL3 OSD / HUD overlay & interactive mouse UI (built-in bitmap font, zero external assets).
#pragma once

#include <SDL3/SDL.h>
#include <string>
#include <vector>

#include "radio.h"
#include "status_parse.h"

namespace fpv {

enum class HudAction {
  None,
  ToggleScan,
  TogglePicker,
  ClosePicker,
  ToggleDvr,
  TakeScreenshot,
  SelectPilot,      // arg0 = pilot index
  SelectChannel,    // arg0 = band index (0..5), arg1 = ch index (0..7)
  SetKindAnalog,
  SetKindHdz,
};

struct HudHitBox {
  SDL_FRect rect{};  // logical window coordinates
  HudAction action = HudAction::None;
  int arg0 = 0;
  int arg1 = 0;
};

struct HudState {
  bool visible = true;
  bool picker_open = false;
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
  float mouse_x = -1.0f;
  float mouse_y = -1.0f;
  RadioStatus status;
  std::vector<kp::Pilot> pilots;
};

void render_hud(SDL_Renderer *renderer, int logical_w, int logical_h, float dpi_scale, const HudState &hud,
                uint64_t now_ms, std::vector<HudHitBox> *out_hits = nullptr);

}  // namespace fpv
