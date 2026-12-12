// SPDX-License-Identifier: GPL-2.0-only
#include "hud.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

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

void fill_rect(SDL_Renderer *r, float dpi, float x, float y, float w, float h, Uint8 red, Uint8 g, Uint8 b, Uint8 a) {
  SDL_SetRenderScale(r, dpi, dpi);
  SDL_SetRenderDrawColor(r, red, g, b, a);
  const SDL_FRect rc{x, y, w, h};
  SDL_RenderFillRect(r, &rc);
  SDL_SetRenderScale(r, 1.0f, 1.0f);
}

void draw_text(SDL_Renderer *r, float dpi, float x, float y, float scale, Uint8 red, Uint8 g, Uint8 b,
               const std::string &text) {
  const float s = scale * dpi;
  SDL_SetRenderScale(r, s, s);
  // Subtle drop shadow for legibility over bright FPV skies
  SDL_SetRenderDrawColor(r, 0, 0, 0, 210);
  SDL_RenderDebugText(r, x / scale + 1.0f, y / scale + 1.0f, text.c_str());
  SDL_SetRenderDrawColor(r, red, g, b, 255);
  SDL_RenderDebugText(r, x / scale, y / scale, text.c_str());
  SDL_SetRenderScale(r, 1.0f, 1.0f);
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

}  // namespace

void render_hud(SDL_Renderer *r, int win_w, int win_h, float dpi, const HudState &hud, uint64_t now_ms) {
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
  } else if (hud.status.mode == "scan") {
    const float bw = 520.0f, bh = 96.0f;
    const float bx = (win_w - bw) * 0.5f, by = (win_h - bh) * 0.5f;
    fill_rect(r, dpi, bx, by, bw, bh, 14, 18, 26, 215);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "SCANNING 5.8 GHz... (%d / %d)", hud.status.scan_step, hud.status.scan_steps);
    draw_text(r, dpi, bx + 24.0f, by + 22.0f, 1.8f, 250, 215, 85, buf);
    draw_text(r, dpi, bx + 24.0f, by + 58.0f, 1.3f, 200, 210, 220,
              "Press [S] to stop scan early, or [Up/Down] to tune manually");
  } else if (!hud.has_video_frame && hud.status.mode == "idle") {
    const float bw = 520.0f, bh = 92.0f;
    const float bx = (win_w - bw) * 0.5f, by = (win_h - bh) * 0.5f;
    fill_rect(r, dpi, bx, by, bw, bh, 14, 18, 26, 210);
    draw_text(r, dpi, bx + 24.0f, by + 20.0f, 1.8f, 215, 225, 235, "NO ACTIVE VTX FOUND");
    draw_text(r, dpi, bx + 24.0f, by + 56.0f, 1.3f, 185, 200, 215,
              "Press [S] to scan again, or [Up/Down] to tune manually");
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

  if (!hud.visible) return;

  // ---- Top status bar ----
  fill_rect(r, dpi, 0.0f, 0.0f, static_cast<float>(win_w), 52.0f, 8, 12, 18, 185);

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
  draw_text(r, dpi, 14.0f, 8.0f, 1.6f, 240, 245, 255, left1);

  // Lock badge + Signal bars
  const char *state_lbl = st.mode == "scan" ? "SCAN" : st.watch_locked ? (st.holding ? "HOLD" : "LOCK") : "NO SYNC";
  Uint8 sr = 235, sg = 85, sb = 85;
  if (st.mode == "scan") { sr = 250; sg = 210; sb = 70; }
  else if (st.watch_locked && !st.holding) { sr = 75; sg = 230; sb = 120; }
  else if (st.watch_locked && st.holding) { sr = 245; sg = 185; sb = 65; }
  draw_text(r, dpi, 14.0f, 30.0f, 1.3f, sr, sg, sb, state_lbl);

  draw_signal_bars(r, dpi, 100.0f, 27.0f, st.watch_bars);

  char sig_buf[128] = "";
  if (st.have_ant_snr) {
    std::snprintf(sig_buf, sizeof(sig_buf), "A:%+.0fdB B:%+.0fdB%s",
                  st.ant_snr_a, st.ant_snr_b,
                  st.ant_active == 0 ? " [A]" : st.ant_active == 1 ? " [B]" : "");
  } else if (st.snr_db >= 0) {
    std::snprintf(sig_buf, sizeof(sig_buf), "SNR %.1f dB", st.snr_db);
  }
  if (sig_buf[0]) draw_text(r, dpi, 138.0f, 30.0f, 1.3f, 210, 220, 230, sig_buf);

  // Right side metrics
  char right1[192];
  std::snprintf(right1, sizeof(right1), "%.1f fps | %.1f ms | %s %.0fMS/s",
                st.watch_fps, st.watch_latency_ms,
                st.usb3 ? "USB3" : "USB2",
                st.watch_msps > 0 ? st.watch_msps : 20.0);
  const float r1_w = static_cast<float>(std::strlen(right1)) * 8.0f * 1.4f;
  draw_text(r, dpi, std::max(360.0f, win_w - r1_w - 14.0f), 8.0f, 1.4f, 225, 235, 245, right1);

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
  const float r2_w = static_cast<float>(std::strlen(right2)) * 8.0f * 1.25f;
  draw_text(r, dpi, std::max(360.0f, win_w - r2_w - 14.0f), 30.0f, 1.25f, 175, 195, 215, right2);

  // ---- Bottom bar: detected pilots + controls ----
  const bool has_pilots = !hud.pilots.empty();
  const float bot_h = has_pilots ? 52.0f : 28.0f;
  const float bot_y = static_cast<float>(win_h) - bot_h;
  fill_rect(r, dpi, 0.0f, bot_y, static_cast<float>(win_w), bot_h, 8, 12, 18, 185);

  if (has_pilots) {
    std::string plist = "PILOTS:";
    const size_t max_p = std::min<size_t>(hud.pilots.size(), 9);
    for (size_t i = 0; i < max_p; i++) {
      const auto &p = hud.pilots[i];
      char item[96];
      std::snprintf(item, sizeof(item), " [%zu]%s %.0f(%s)",
                    i + 1,
                    p.name.empty() ? "" : p.name.c_str(),
                    p.hz / 1e6,
                    p.kind == kp::Kind::Hdz ? "HDZ" : (p.std_name.empty() ? "ANA" : p.std_name.c_str()));
      plist += item;
    }
    draw_text(r, dpi, 12.0f, bot_y + 6.0f, 1.25f, 145, 235, 175, plist);
  }

  const char *help =
      "[S]Scan [Up/Dn]Ch [B]Band [M]Ana/HDZ [D]Div [C]Comb [I]ELA [V]DVR [P]Shot [G/+/-]Gain [F]Full [H]HUD [Q]Quit";
  draw_text(r, dpi, 12.0f, static_cast<float>(win_h) - 20.0f, 1.15f, 175, 185, 200, help);
}

}  // namespace fpv
