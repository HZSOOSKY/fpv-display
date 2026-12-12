// SPDX-License-Identifier: GPL-2.0-only
#include "hud.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "channels.h"

namespace fpv {
namespace {

const char *div_short(kp::Diversity d) {
  switch (d) {
    case kp::Diversity::One: return "A";
    case kp::Diversity::Combine: return "COMB";
    case kp::Diversity::Best: return "BEST";
  }
  return "?";
}

bool point_in(float x, float y, const SDL_FRect &rc) {
  return x >= rc.x && x <= rc.x + rc.w && y >= rc.y && y <= rc.y + rc.h;
}

void fill_rect(SDL_Renderer *r, float dpi, float x, float y, float w, float h, Uint8 red, Uint8 g, Uint8 b, Uint8 a) {
  SDL_SetRenderScale(r, dpi, dpi);
  SDL_SetRenderDrawColor(r, red, g, b, a);
  const SDL_FRect rc{x, y, w, h};
  SDL_RenderFillRect(r, &rc);
  SDL_SetRenderScale(r, 1.0f, 1.0f);
}

void stroke_rect(SDL_Renderer *r, float dpi, float x, float y, float w, float h, Uint8 red, Uint8 g, Uint8 b, Uint8 a) {
  SDL_SetRenderScale(r, dpi, dpi);
  SDL_SetRenderDrawColor(r, red, g, b, a);
  const SDL_FRect rc{x, y, w, h};
  SDL_RenderRect(r, &rc);
  SDL_SetRenderScale(r, 1.0f, 1.0f);
}

void draw_text(SDL_Renderer *r, float dpi, float x, float y, float scale, Uint8 red, Uint8 g, Uint8 b,
               const std::string &text) {
  const float s = scale * dpi;
  SDL_SetRenderScale(r, s, s);
  SDL_SetRenderDrawColor(r, 0, 0, 0, 210);
  SDL_RenderDebugText(r, x / scale + 1.0f, y / scale + 1.0f, text.c_str());
  SDL_SetRenderDrawColor(r, red, g, b, 255);
  SDL_RenderDebugText(r, x / scale, y / scale, text.c_str());
  SDL_SetRenderScale(r, 1.0f, 1.0f);
}

void draw_button(SDL_Renderer *r, float dpi, const SDL_FRect &rc, const std::string &label, float text_scale,
                 bool active, bool hovered, bool danger, std::vector<HudHitBox> *hits, HudAction action, int arg0 = 0,
                 int arg1 = 0) {
  Uint8 br = 26, bg = 34, bb = 48, ba = 220;
  Uint8 er = 72, eg = 92, eb = 122;
  Uint8 tr = 225, tg = 235, tb = 248;
  if (danger) {
    br = hovered ? 165 : 130;
    bg = 28;
    bb = 34;
    er = 235;
    eg = 85;
    eb = 85;
    tr = 255;
    tg = 235;
    tb = 235;
  } else if (active) {
    br = hovered ? 36 : 24;
    bg = hovered ? 115 : 92;
    bb = hovered ? 145 : 120;
    er = 110;
    eg = 220;
    eb = 255;
    tr = 245;
    tg = 252;
    tb = 255;
  } else if (hovered) {
    br = 46;
    bg = 62;
    bb = 86;
    er = 130;
    eg = 175;
    eb = 230;
    tr = 255;
    tg = 255;
    tb = 255;
  }
  fill_rect(r, dpi, rc.x, rc.y, rc.w, rc.h, br, bg, bb, ba);
  stroke_rect(r, dpi, rc.x, rc.y, rc.w, rc.h, er, eg, eb, 220);

  const float tw = static_cast<float>(label.size()) * 8.0f * text_scale;
  const float th = 8.0f * text_scale;
  draw_text(r, dpi, rc.x + (rc.w - tw) * 0.5f, rc.y + (rc.h - th) * 0.5f, text_scale, tr, tg, tb, label);

  if (hits && action != HudAction::None) {
    hits->push_back(HudHitBox{rc, action, arg0, arg1});
  }
}

void draw_signal_bars(SDL_Renderer *r, float dpi, float x, float y, int bars) {
  for (int i = 0; i < 4; i++) {
    const float bh = 6.0f + i * 4.0f;
    const float bx = x + i * 7.0f;
    const float by = y + (18.0f - bh);
    if (i < bars) {
      if (bars <= 1) fill_rect(r, dpi, bx, by, 5.0f, bh, 235, 75, 75, 255);
      else if (bars == 2) fill_rect(r, dpi, bx, by, 5.0f, bh, 240, 195, 55, 255);
      else fill_rect(r, dpi, bx, by, 5.0f, bh, 75, 225, 115, 255);
    } else {
      fill_rect(r, dpi, bx, by, 5.0f, bh, 80, 85, 95, 180);
    }
  }
}

void render_channel_picker(SDL_Renderer *r, int win_w, int win_h, float dpi, const HudState &hud,
                           std::vector<HudHitBox> *hits) {
  const float pw = std::min(static_cast<float>(win_w) - 32.0f, 760.0f);
  const float ph = std::min(static_cast<float>(win_h) - 120.0f, 410.0f);
  const float px = (win_w - pw) * 0.5f;
  const float py = (win_h - ph) * 0.5f;

  // Dim backdrop; clicking outside closes the picker
  fill_rect(r, dpi, 0.0f, 0.0f, static_cast<float>(win_w), static_cast<float>(win_h), 4, 6, 10, 150);
  if (hits) {
    hits->push_back(HudHitBox{{0.0f, 0.0f, static_cast<float>(win_w), static_cast<float>(win_h)},
                              HudAction::ClosePicker, 0, 0});
  }

  fill_rect(r, dpi, px, py, pw, ph, 14, 20, 30, 242);
  stroke_rect(r, dpi, px, py, pw, ph, 88, 130, 180, 230);
  // Eat clicks inside panel background so they don't dismiss it accidentally
  if (hits) hits->push_back(HudHitBox{{px, py, pw, ph}, HudAction::None, 0, 0});

  draw_text(r, dpi, px + 16.0f, py + 14.0f, 1.6f, 235, 245, 255, "5.8 GHz CHANNEL PICKER");

  // Analog / HDZero mode toggle + Close button
  const bool is_hdz = hud.manual_kind == kp::Kind::Hdz;
  const SDL_FRect btn_ana{px + pw - 270.0f, py + 10.0f, 84.0f, 26.0f};
  const SDL_FRect btn_hdz{px + pw - 180.0f, py + 10.0f, 84.0f, 26.0f};
  const SDL_FRect btn_cls{px + pw - 86.0f, py + 10.0f, 72.0f, 26.0f};
  draw_button(r, dpi, btn_ana, "ANALOG", 1.2f, !is_hdz, point_in(hud.mouse_x, hud.mouse_y, btn_ana), false, hits,
              HudAction::SetKindAnalog);
  draw_button(r, dpi, btn_hdz, "HDZERO", 1.2f, is_hdz, point_in(hud.mouse_x, hud.mouse_y, btn_hdz), false, hits,
              HudAction::SetKindHdz);
  draw_button(r, dpi, btn_cls, "CLOSE", 1.2f, false, point_in(hud.mouse_x, hud.mouse_y, btn_cls), false, hits,
              HudAction::ClosePicker);

  const float grid_x = px + 88.0f;
  const float grid_y = py + 52.0f;
  const float grid_w = pw - 104.0f;
  const float grid_h = ph - 70.0f;
  const float cell_w = (grid_w - 7.0f * 6.0f) / 8.0f;
  const float cell_h = (grid_h - 5.0f * 6.0f) / 6.0f;

  const double active_mhz = hud.status.watch_hz > 0 ? hud.status.watch_hz / 1e6 : hud.manual_mhz;

  for (int b = 0; b < static_cast<int>(kBands.size()); b++) {
    const float ry = grid_y + b * (cell_h + 6.0f);
    char blbl[32];
    std::snprintf(blbl, sizeof(blbl), "%c %s", kBands[b].code, kBands[b].label);
    draw_text(r, dpi, px + 14.0f, ry + cell_h * 0.5f - 6.0f, 1.15f, 175, 200, 225, blbl);

    for (int c = 0; c < 8; c++) {
      const float cx = grid_x + c * (cell_w + 6.0f);
      const SDL_FRect rc{cx, ry, cell_w, cell_h};
      const int mhz = kBands[b].mhz[c];
      const bool selected = std::fabs(active_mhz - mhz) < 1.5;
      const bool hov = point_in(hud.mouse_x, hud.mouse_y, rc);

      // Highlight cell background & register hit box
      draw_button(r, dpi, rc, "", 1.0f, selected, hov, false, hits, HudAction::SelectChannel, b, c);

      char l1[16], l2[16];
      std::snprintf(l1, sizeof(l1), "%c%d", kBands[b].code, c + 1);
      std::snprintf(l2, sizeof(l2), "%d", mhz);
      const float w1 = static_cast<float>(std::strlen(l1)) * 8.0f * 1.35f;
      const float w2 = static_cast<float>(std::strlen(l2)) * 8.0f * 1.05f;
      draw_text(r, dpi, cx + (cell_w - w1) * 0.5f, ry + 7.0f, 1.35f,
                selected ? 255 : 230, selected ? 255 : 240, 255, l1);
      draw_text(r, dpi, cx + (cell_w - w2) * 0.5f, ry + cell_h - 17.0f, 1.05f,
                selected ? 215 : 155, selected ? 245 : 180, selected ? 255 : 205, l2);
    }
  }
}

}  // namespace

void render_hud(SDL_Renderer *r, int win_w, int win_h, float dpi, const HudState &hud, uint64_t now_ms,
                std::vector<HudHitBox> *out_hits) {
  if (out_hits) out_hits->clear();
  if (dpi < 1.0f) dpi = 1.0f;
  SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);

  // Center message when opening, errored, or scanning without a locked frame yet.
  if (hud.opening) {
    const float bw = 540.0f, bh = 96.0f;
    const float bx = (win_w - bw) * 0.5f, by = (win_h - bh) * 0.5f;
    fill_rect(r, dpi, bx, by, bw, bh, 14, 18, 26, 220);
    draw_text(r, dpi, bx + 24.0f, by + 22.0f, 2.0f, 120, 215, 255, "OPENING USB ADAPTER...");
    draw_text(r, dpi, bx + 24.0f, by + 58.0f, 1.4f, 200, 210, 220, "Loading RTL8812BU/8822BU firmware (2-4 s)");
  } else if (!hud.open_error.empty()) {
    const float bw = std::min(static_cast<float>(win_w) - 40.0f, 760.0f), bh = 128.0f;
    const float bx = (win_w - bw) * 0.5f, by = (win_h - bh) * 0.5f;
    fill_rect(r, dpi, bx, by, bw, bh, 45, 14, 16, 235);
    draw_text(r, dpi, bx + 20.0f, by + 18.0f, 1.8f, 255, 120, 120, "ADAPTER OPEN FAILED");
    draw_text(r, dpi, bx + 20.0f, by + 54.0f, 1.3f, 245, 230, 230, hud.open_error);
    draw_text(r, dpi, bx + 20.0f, by + 88.0f, 1.3f, 190, 210, 235,
              "Plug TP-Link Archer T3U Plus into USB 3 port and press [O] to retry.");
  } else if (hud.status.mode == "scan" && !hud.picker_open) {
    const float bw = 520.0f, bh = 96.0f;
    const float bx = (win_w - bw) * 0.5f, by = (win_h - bh) * 0.5f;
    fill_rect(r, dpi, bx, by, bw, bh, 14, 18, 26, 215);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "SCANNING 5.8 GHz... (%d / %d)", hud.status.scan_step, hud.status.scan_steps);
    draw_text(r, dpi, bx + 24.0f, by + 22.0f, 1.8f, 250, 215, 85, buf);
    draw_text(r, dpi, bx + 24.0f, by + 58.0f, 1.3f, 200, 210, 220,
              "Press [S] to stop scan early, or click [CH] to tune manually");
  } else if (!hud.has_video_frame && hud.status.mode == "idle" && !hud.picker_open) {
    const float bw = 520.0f, bh = 92.0f;
    const float bx = (win_w - bw) * 0.5f, by = (win_h - bh) * 0.5f;
    fill_rect(r, dpi, bx, by, bw, bh, 14, 18, 26, 210);
    draw_text(r, dpi, bx + 24.0f, by + 20.0f, 1.8f, 215, 225, 235, "NO ACTIVE VTX FOUND");
    draw_text(r, dpi, bx + 24.0f, by + 56.0f, 1.3f, 185, 200, 215,
              "Click [SCAN] or [CH], or press [Up/Down] to tune manually");
  }

  // Toast notification
  if (!hud.toast.empty() && now_ms < hud.toast_until_ms) {
    const float tw = std::min(static_cast<float>(win_w) - 40.0f, std::max(240.0f, hud.toast.size() * 11.5f + 32.0f));
    const float tx = (win_w - tw) * 0.5f;
    const float ty = 64.0f;
    fill_rect(r, dpi, tx, ty, tw, 32.0f, 18, 28, 42, 220);
    draw_text(r, dpi, tx + 14.0f, ty + 9.0f, 1.4f, 145, 225, 255, hud.toast);
  }

  // Recording indicator (shown even if HUD is hidden so the user knows DVR is active)
  if (hud.dvr_recording) {
    const int sec = static_cast<int>(hud.dvr_elapsed_s);
    char rec_buf[48];
    std::snprintf(rec_buf, sizeof(rec_buf), "REC %02d:%02d", sec / 60, sec % 60);
    const float rx = 14.0f;
    const float ry = hud.visible ? 62.0f : 14.0f;
    fill_rect(r, dpi, rx, ry, 128.0f, 28.0f, 45, 10, 12, 215);
    const bool blink = ((now_ms / 500) % 2) == 0;
    fill_rect(r, dpi, rx + 10.0f, ry + 8.0f, 12.0f, 12.0f, blink ? 255 : 150, 45, 45, 255);
    draw_text(r, dpi, rx + 28.0f, ry + 8.0f, 1.4f, 255, 225, 225, rec_buf);
  }

  if (hud.visible) {
    // ---- Top status bar ----
    fill_rect(r, dpi, 0.0f, 0.0f, static_cast<float>(win_w), 54.0f, 8, 12, 18, 195);

    const auto &st = hud.status;
    const bool is_hdz = st.watch_kind == "hdzero";
    const double mhz = st.watch_hz > 0 ? st.watch_hz / 1e6 : hud.manual_mhz;
    const std::string ch_label = !st.watch_name.empty() ? st.watch_name : hud.manual_ch_name;

    char left1[160];
    if (is_hdz) {
      std::snprintf(left1, sizeof(left1), "HDZERO %s  %s %.0f MHz",
                    st.hdz_format.empty() ? "" : st.hdz_format.c_str(), ch_label.c_str(), mhz);
    } else {
      const char *std_s = st.std_name.empty() || st.std_name == "?" ? "ANALOG" : st.std_name.c_str();
      std::snprintf(left1, sizeof(left1), "%s%s  %s %.0f MHz",
                    std_s, st.colour ? " COLOR" : "", ch_label.c_str(), mhz);
    }
    draw_text(r, dpi, 14.0f, 8.0f, 1.55f, 240, 245, 255, left1);

    // Lock badge + Signal bars
    const char *state_lbl = st.mode == "scan" ? "SCAN" : st.watch_locked ? (st.holding ? "HOLD" : "LOCK") : "NO SYNC";
    Uint8 sr = 235, sg = 85, sb = 85;
    if (st.mode == "scan") { sr = 250; sg = 210; sb = 70; }
    else if (st.watch_locked && !st.holding) { sr = 75; sg = 230; sb = 120; }
    else if (st.watch_locked && st.holding) { sr = 245; sg = 185; sb = 65; }
    draw_text(r, dpi, 14.0f, 32.0f, 1.25f, sr, sg, sb, state_lbl);

    draw_signal_bars(r, dpi, 96.0f, 29.0f, st.watch_bars);

    char sig_buf[128] = "";
    if (st.have_ant_snr) {
      std::snprintf(sig_buf, sizeof(sig_buf), "A:%+.0fdB B:%+.0fdB%s",
                    st.ant_snr_a, st.ant_snr_b,
                    st.ant_active == 0 ? " [A]" : st.ant_active == 1 ? " [B]" : "");
    } else if (st.snr_db >= 0) {
      std::snprintf(sig_buf, sizeof(sig_buf), "SNR %.1f dB", st.snr_db);
    }
    if (sig_buf[0]) draw_text(r, dpi, 134.0f, 32.0f, 1.25f, 210, 220, 230, sig_buf);

    // Center-left interactive toolbar buttons (when window is wide enough)
    if (win_w >= 840) {
      const float bx0 = 330.0f;
      const float by0 = 13.0f;
      const SDL_FRect b_scan{bx0, by0, 62.0f, 28.0f};
      const SDL_FRect b_ch{bx0 + 68.0f, by0, 50.0f, 28.0f};
      const SDL_FRect b_rec{bx0 + 124.0f, by0, 58.0f, 28.0f};
      const SDL_FRect b_shot{bx0 + 188.0f, by0, 58.0f, 28.0f};

      const bool scanning = st.mode == "scan";
      draw_button(r, dpi, b_scan, scanning ? "STOP" : "SCAN", 1.15f, scanning,
                  point_in(hud.mouse_x, hud.mouse_y, b_scan), false, out_hits, HudAction::ToggleScan);
      draw_button(r, dpi, b_ch, "CH", 1.15f, hud.picker_open,
                  point_in(hud.mouse_x, hud.mouse_y, b_ch), false, out_hits, HudAction::TogglePicker);
      draw_button(r, dpi, b_rec, hud.dvr_recording ? "STOP" : "REC", 1.15f, false,
                  point_in(hud.mouse_x, hud.mouse_y, b_rec), hud.dvr_recording, out_hits, HudAction::ToggleDvr);
      draw_button(r, dpi, b_shot, "SHOT", 1.15f, false,
                  point_in(hud.mouse_x, hud.mouse_y, b_shot), false, out_hits, HudAction::TakeScreenshot);
    }

    // Right side metrics
    char right1[192];
    std::snprintf(right1, sizeof(right1), "%.1f fps | %.1f ms | %s %.0fMS/s",
                  st.watch_fps, st.watch_latency_ms,
                  st.usb3 ? "USB3" : "USB2",
                  st.watch_msps > 0 ? st.watch_msps : static_cast<double>(hud.rate_msps));
    const float r1_w = static_cast<float>(std::strlen(right1)) * 8.0f * 1.35f;
    draw_text(r, dpi, std::max(590.0f, win_w - r1_w - 14.0f), 8.0f, 1.35f, 225, 235, 245, right1);

    char gain_s[32];
    if (st.gain_auto) {
      if (st.gain_db >= 0) std::snprintf(gain_s, sizeof(gain_s), "AUTO(%.0fdB)", st.gain_db);
      else std::snprintf(gain_s, sizeof(gain_s), "AUTO");
    } else if (st.gain_db < 0) {
      std::snprintf(gain_s, sizeof(gain_s), "AGC");
    } else {
      std::snprintf(gain_s, sizeof(gain_s), "%.0fdB", st.gain_db);
    }

    char right2[224];
    std::snprintf(right2, sizeof(right2), "DIV:%s | GAIN:%s%s%s%s | DROP:%llu",
                  div_short(hud.diversity), gain_s,
                  hud.comb ? " | COMB" : "",
                  hud.smooth_lines ? " | ELA" : "",
                  hud.undc ? "" : " | noDC",
                  static_cast<unsigned long long>(st.watch_dropped));
    const float r2_w = static_cast<float>(std::strlen(right2)) * 8.0f * 1.2f;
    draw_text(r, dpi, std::max(590.0f, win_w - r2_w - 14.0f), 32.0f, 1.2f, 175, 195, 215, right2);

    // ---- Bottom bar: clickable pilot chips + controls ----
    const bool has_pilots = !hud.pilots.empty();
    const float bot_h = has_pilots ? 60.0f : 28.0f;
    const float bot_y = static_cast<float>(win_h) - bot_h;
    fill_rect(r, dpi, 0.0f, bot_y, static_cast<float>(win_w), bot_h, 8, 12, 18, 195);

    if (has_pilots) {
      draw_text(r, dpi, 12.0f, bot_y + 11.0f, 1.2f, 155, 225, 180, "PILOTS:");
      float px = 88.0f;
      const size_t max_p = std::min<size_t>(hud.pilots.size(), 9);
      for (size_t i = 0; i < max_p; i++) {
        const auto &p = hud.pilots[i];
        char item[96];
        std::snprintf(item, sizeof(item), "[%zu] %s %.0f (%s)",
                      i + 1,
                      p.name.empty() ? "CH" : p.name.c_str(),
                      p.hz / 1e6,
                      p.kind == kp::Kind::Hdz ? "HDZ" : (p.std_name.empty() ? "ANA" : p.std_name.c_str()));
        const float bw = static_cast<float>(std::strlen(item)) * 8.0f * 1.1f + 16.0f;
        if (px + bw > win_w - 10.0f) break;
        const SDL_FRect rc{px, bot_y + 5.0f, bw, 24.0f};
        const bool is_cur = st.mode == "watch" && std::fabs(st.watch_hz - p.hz) < 4e6 &&
                            ((p.kind == kp::Kind::Hdz) == (st.watch_kind == "hdzero"));
        draw_button(r, dpi, rc, item, 1.1f, is_cur, point_in(hud.mouse_x, hud.mouse_y, rc), false, out_hits,
                    HudAction::SelectPilot, static_cast<int>(i));
        px += bw + 6.0f;
      }
    }

    const char *help =
        "[S]Scan [Space]CH Picker [Up/Dn]Ch [B]Band [M]Ana/HDZ [D]Div [C]Comb [I]ELA [V]DVR [P]Shot [F]Full [H]HUD [Q]Quit";
    draw_text(r, dpi, 12.0f, static_cast<float>(win_h) - 19.0f, 1.1f, 175, 185, 200, help);
  }

  // Channel picker overlay drawn last (on top of everything; its hitboxes have priority from back to front).
  if (hud.picker_open) {
    render_channel_picker(r, win_w, win_h, dpi, hud, out_hits);
  }
}

}  // namespace fpv
