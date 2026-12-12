// SPDX-License-Identifier: GPL-2.0-only
// fpv-display: Native macOS / cross-platform 5.8 GHz FPV video receiver (Analog NTSC/PAL & HDZero)
// using TP-Link Archer T3U Plus and compatible Realtek RTL8812BU/8822BU USB Wi-Fi adapters.

#include <SDL3/SDL.h>
#include <libusb.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "channels.h"
#include "config.h"
#include "hud.h"
#include "log.h"
#include "picture_hooks.h"
#include "radio.h"
#include "receiver.h"
#include "recorder.h"
#include "status_parse.h"
#include "usbmode.h"

namespace {

struct SharedFrame {
  std::mutex m;
  std::vector<uint8_t> pixels;
  int width = 0;
  int height = 0;
  int dirty_y0 = 0;
  int dirty_y1 = 0;
  bool dirty = false;
  bool full_refresh = false;
  bool is_hdz = false;
  uint64_t seq = 0;
  std::chrono::steady_clock::time_point last_rx{};
};

struct AppOptions {
  std::string start_mode = "scan";  // "scan" | "watch"
  int scan_systems = kp::kAnalog;   // default analog scan (fast); --scan both / hdz also supported
  double watch_mhz = 5769.0;
  fpv::ChannelRef ch_ref{0, 3};     // R4
  kp::Kind kind = kp::Kind::Analog;
  kp::Diversity diversity = kp::Diversity::Combine;
  double gain_db = kp::Radio::kGainAuto;
  bool comb = true;
  bool smooth_lines = true;
  bool undc = true;
  bool strips = true;
  int rate_msps = 40;
  bool hud_visible = true;
  bool fullscreen = false;
  bool verbose = false;
  bool auto_usb3 = true;
  bool reset_config = false;
  std::string output_dir;
};

// Cold-plugged RTL8822BU adapters often enumerate at USB 2 (480 Mbps) on macOS.
// Request a one-shot USB 2 -> USB 3 switch via register write and wait for re-enumeration.
void try_switch_to_usb3() {
  libusb_context *ctx = nullptr;
  if (libusb_init(&ctx) != 0) return;

  auto find_adapter = [&](int &bus, std::string &port, int &speed) -> bool {
    libusb_device **list = nullptr;
    const ssize_t n = libusb_get_device_list(ctx, &list);
    bool found = false;
    for (ssize_t i = 0; i < n; i++) {
      libusb_device_descriptor dd{};
      if (libusb_get_device_descriptor(list[i], &dd) == 0 &&
          wsdr::realtek_pid(dd.idVendor, dd.idProduct) == wsdr::kPid8812bu) {
        bus = libusb_get_bus_number(list[i]);
        uint8_t p[8];
        const int plen = libusb_get_port_numbers(list[i], p, sizeof(p));
        port.clear();
        for (int j = 0; j < plen; j++) port += (j ? "." : "") + std::to_string(p[j]);
        speed = libusb_get_device_speed(list[i]);
        found = true;
        break;
      }
    }
    if (list) libusb_free_device_list(list, 1);
    return found;
  };

  int bus = -1, speed = 0;
  std::string port;
  if (find_adapter(bus, port, speed) && speed < LIBUSB_SPEED_SUPER) {
    std::string detail;
    KP_LOGI("usbmode: RTL8822BU detected at USB 2 (bus %d port %s); requesting USB 3 switch...", bus, port.c_str());
    const auto res = wsdr::request_usb3(wsdr::kPid8812bu, bus, port, &detail, /*force=*/true);
    KP_LOGI("usbmode: switch result=%s %s", wsdr::usb3_switch_name(res), detail.c_str());
    if (res == wsdr::Usb3Switch::Requested) {
      // Wait for disconnect + re-enumeration (typically 1-3 s on macOS).
      std::this_thread::sleep_for(std::chrono::milliseconds(800));
      for (int attempt = 0; attempt < 30; attempt++) {
        int nb = -1, ns = 0;
        std::string np;
        if (find_adapter(nb, np, ns)) {
          KP_LOGI("usbmode: re-enumerated at bus %d port %s (%s)", nb, np.c_str(),
                  ns >= LIBUSB_SPEED_SUPER ? "USB 3 SuperSpeed" : "USB 2 HighSpeed");
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
      }
      // Small settle pause after OS registration
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
  }

  libusb_exit(ctx);
}

void print_usage(const char *prog) {
  std::fprintf(stderr,
               "Usage: %s [options]\n"
               "  --scan [analog|hdz|both]    Start by scanning 5.8 GHz bands (default: analog)\n"
               "  --watch <CH|MHz>            Tune directly to channel (e.g. R4, F3) or MHz (e.g. 5780)\n"
               "  --kind <analog|hdz>         Video system for --watch (default: analog)\n"
               "  --antennas <1|2|best>       Antenna mode: 1=A, 2=Combine (default), best=Best\n"
               "  --gain <auto|dB>            Auto gain (default) or fixed 0..49 dB\n"
               "  --comb / --no-comb          3-line adaptive comb filter (default: ON, removes OSD color fringes)\n"
               "  --smooth / --no-smooth      5-dir edge-adaptive deinterlacing (default: ON, smooths jagged text)\n"
               "  --no-undc                   Disable adapter DC-filter blind-spot repair\n"
               "  --no-strips                 Disable strip-by-strip low-latency updates\n"
               "  --rate <20|40>              Analog sample rate in MS/s (default: 40 for cleaner FM edges)\n"
               "  --fullscreen                Start in fullscreen mode\n"
               "  --no-hud                    Hide HUD overlay initially\n"
               "  --no-usb3-switch            Skip automatic USB 2 -> USB 3 mode switch\n"
               "  --output-dir <DIR>          Directory for DVR MP4 & PNG screenshots\n"
               "  --reset-config              Ignore saved user preferences on startup\n"
               "  -v                          Verbose radio/DSP logging to stderr\n"
               "  -h, --help                  Show this help\n",
               prog);
}

bool parse_args(int argc, char **argv, AppOptions &opt) {
  auto is_hdz = [](const std::string &v) { return v == "hdz" || v == "hdzero"; };
  for (int i = 1; i < argc; i++) {
    const std::string k = argv[i];
    if (k == "-h" || k == "--help") {
      print_usage(argv[0]);
      std::exit(0);
    } else if (k == "--scan") {
      opt.start_mode = "scan";
      if (i + 1 < argc && argv[i + 1][0] != '-') {
        const std::string v = argv[++i];
        if (v == "analog") opt.scan_systems = kp::kAnalog;
        else if (is_hdz(v)) opt.scan_systems = kp::kHdz;
        else if (v == "both") opt.scan_systems = kp::kBoth;
        else {
          std::fprintf(stderr, "error: invalid --scan value: %s\n", v.c_str());
          return false;
        }
      }
    } else if (k == "--watch" && i + 1 < argc) {
      opt.start_mode = "watch";
      const std::string v = argv[++i];
      if (!fpv::parse_channel_or_mhz(v, opt.watch_mhz, &opt.ch_ref)) {
        std::fprintf(stderr, "error: invalid channel or MHz: %s (expected e.g. R4, F3, 5780)\n", v.c_str());
        return false;
      }
    } else if (k == "--kind" && i + 1 < argc) {
      const std::string v = argv[++i];
      if (v == "analog") opt.kind = kp::Kind::Analog;
      else if (is_hdz(v)) opt.kind = kp::Kind::Hdz;
      else {
        std::fprintf(stderr, "error: invalid --kind value: %s\n", v.c_str());
        return false;
      }
    } else if (k == "--antennas" && i + 1 < argc) {
      const std::string v = argv[++i];
      if (v == "1") opt.diversity = kp::Diversity::One;
      else if (v == "2" || v == "combine") opt.diversity = kp::Diversity::Combine;
      else if (v == "best") opt.diversity = kp::Diversity::Best;
      else {
        std::fprintf(stderr, "error: invalid --antennas value: %s\n", v.c_str());
        return false;
      }
    } else if (k == "--gain" && i + 1 < argc) {
      const std::string v = argv[++i];
      opt.gain_db = (v == "auto") ? kp::Radio::kGainAuto : std::atof(v.c_str());
    } else if (k == "--comb") {
      opt.comb = true;
    } else if (k == "--no-comb") {
      opt.comb = false;
    } else if (k == "--smooth") {
      opt.smooth_lines = true;
    } else if (k == "--no-smooth") {
      opt.smooth_lines = false;
    } else if (k == "--no-undc") {
      opt.undc = false;
    } else if (k == "--no-strips") {
      opt.strips = false;
    } else if (k == "--rate" && i + 1 < argc) {
      opt.rate_msps = std::atoi(argv[++i]);
      if (opt.rate_msps != 20 && opt.rate_msps != 40) {
        std::fprintf(stderr, "error: --rate must be 20 or 40\n");
        return false;
      }
    } else if (k == "--fullscreen") {
      opt.fullscreen = true;
    } else if (k == "--no-hud") {
      opt.hud_visible = false;
    } else if (k == "--no-usb3-switch") {
      opt.auto_usb3 = false;
    } else if (k == "--output-dir" && i + 1 < argc) {
      opt.output_dir = argv[++i];
    } else if (k == "--reset-config") {
      opt.reset_config = true;
    } else if (k == "-v") {
      opt.verbose = true;
    } else {
      std::fprintf(stderr, "error: unknown option: %s\n", k.c_str());
      print_usage(argv[0]);
      return false;
    }
  }
  return true;
}

// Lightweight PRNG for static snow texture when no video lock is active.
void fill_snow(std::vector<uint8_t> &buf, int w, int h, uint32_t &seed) {
  buf.resize(static_cast<size_t>(w) * h * 4);
  uint32_t s = seed;
  uint8_t *p = buf.data();
  const size_t n = static_cast<size_t>(w) * h;
  for (size_t i = 0; i < n; i++) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    const uint8_t v = static_cast<uint8_t>(24 + (s & 0x3f));
    p[0] = v;
    p[1] = v;
    p[2] = static_cast<uint8_t>(v + 4);
    p[3] = 0xff;
    p += 4;
  }
  seed = s;
}

SDL_FRect fit_aspect(int win_w, int win_h, float aspect) {
  const float wf = static_cast<float>(win_w);
  const float hf = static_cast<float>(win_h);
  if (wf <= 0 || hf <= 0 || aspect <= 0) return {0, 0, wf, hf};
  const float win_aspect = wf / hf;
  if (win_aspect > aspect) {
    const float w = hf * aspect;
    return {(wf - w) * 0.5f, 0.0f, w, hf};
  }
  const float h = wf / aspect;
  return {0.0f, (hf - h) * 0.5f, wf, h};
}

}  // namespace

int main(int argc, char **argv) {
  bool skip_saved = false;
  for (int i = 1; i < argc; i++) {
    if (std::string(argv[i]) == "--reset-config") skip_saved = true;
    if (std::string(argv[i]) == "-h" || std::string(argv[i]) == "--help") {
      print_usage(argv[0]);
      return 0;
    }
  }

  std::string config_path;
  if (char *pref = SDL_GetPrefPath("fpv-display", "fpv-display")) {
    config_path = (std::filesystem::path(pref) / "config.ini").string();
    SDL_free(pref);
  }

  AppOptions opt;
  if (!skip_saved && !config_path.empty()) {
    fpv::UserConfig saved;
    if (fpv::load_user_config(config_path, saved)) {
      if (saved.has_last_channel) {
        opt.start_mode = "watch";
        opt.watch_mhz = saved.last_mhz;
        opt.ch_ref = fpv::nearest_channel_ref(saved.last_mhz);
      }
      opt.kind = (saved.last_kind == "hdzero") ? kp::Kind::Hdz : kp::Kind::Analog;
      opt.diversity = saved.diversity == "one"    ? kp::Diversity::One
                      : saved.diversity == "best" ? kp::Diversity::Best
                                                  : kp::Diversity::Combine;
      opt.comb = saved.comb;
      opt.smooth_lines = saved.smooth_lines;
      opt.undc = saved.undc;
      opt.strips = saved.strips;
      opt.rate_msps = saved.rate_msps;
      opt.gain_db = saved.gain_auto ? kp::Radio::kGainAuto : saved.gain_db;
      opt.hud_visible = saved.hud_visible;
    }
  }

  if (!parse_args(argc, argv, opt)) return 2;

  kp::set_log_debug(opt.verbose);

  if (!SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
    return 1;
  }

  SDL_Window *window = nullptr;
  SDL_Renderer *renderer = nullptr;
  if (!SDL_CreateWindowAndRenderer("FPV Display (RTL8812BU / Archer T3U Plus)", 1024, 768,
                                   SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY,
                                   &window, &renderer)) {
    std::fprintf(stderr, "SDL_CreateWindowAndRenderer failed: %s\n", SDL_GetError());
    SDL_Quit();
    return 1;
  }
  // Low-latency presentation: adaptive vsync or vsync 1 to avoid tearing while keeping frame queue minimal.
  if (!SDL_SetRenderVSync(renderer, 1)) {
    SDL_SetRenderVSync(renderer, 0);
  }
  if (opt.fullscreen) SDL_SetWindowFullscreen(window, true);

  if (opt.output_dir.empty()) opt.output_dir = fpv::default_capture_dir();

  SharedFrame shared;
  fpv::DvrRecorder dvr;
  kp::Radio radio([&](const kp::Frame &f) {
    if (!f.data || f.width <= 0 || f.height <= 0) return;
    const size_t row_bytes = static_cast<size_t>(f.width) * 4;
    const size_t total = row_bytes * f.height;
    const int y0 = std::clamp(f.y0, 0, f.height);
    const int y1 = std::clamp(f.y1, y0, f.height);

    bool push_dvr = false;
    std::vector<uint8_t> dvr_copy;
    {
      std::lock_guard<std::mutex> lk(shared.m);
      const bool resized = (shared.width != f.width || shared.height != f.height || shared.pixels.size() != total);
      if (resized) {
        shared.pixels.resize(total);
        shared.width = f.width;
        shared.height = f.height;
        std::memcpy(shared.pixels.data(), f.data, total);
        shared.dirty_y0 = 0;
        shared.dirty_y1 = f.height;
        shared.full_refresh = true;
      } else if (y1 > y0) {
        std::memcpy(shared.pixels.data() + static_cast<size_t>(y0) * row_bytes,
                    f.data + static_cast<size_t>(y0) * row_bytes,
                    static_cast<size_t>(y1 - y0) * row_bytes);
        if (!shared.dirty) {
          shared.dirty_y0 = y0;
          shared.dirty_y1 = y1;
        } else {
          shared.dirty_y0 = std::min(shared.dirty_y0, y0);
          shared.dirty_y1 = std::max(shared.dirty_y1, y1);
        }
      }
      shared.dirty = true;
      shared.is_hdz = (f.std == nullptr);
      shared.seq++;
      shared.last_rx = std::chrono::steady_clock::now();
      if (f.finished() && dvr.is_recording()) {
        push_dvr = true;
        dvr_copy = shared.pixels;
      }
    }
    if (push_dvr) {
      dvr.push_frame(dvr_copy.data(), f.width, f.height);
    }
  });

  fpv::HudState hud;
  hud.visible = opt.hud_visible;
  hud.diversity = opt.diversity;
  hud.comb = opt.comb;
  hud.smooth_lines = opt.smooth_lines;
  hud.undc = opt.undc;
  hud.strips = opt.strips;
  hud.rate_msps = opt.rate_msps;
  hud.manual_kind = opt.kind;
  hud.manual_mhz = opt.watch_mhz;
  hud.manual_ch_name = opt.ch_ref.name();
  fpv_set_smooth_lines(opt.smooth_lines);

  auto show_toast = [&](const std::string &msg, uint64_t ms = 2200) {
    hud.toast = msg;
    hud.toast_until_ms = SDL_GetTicks() + ms;
  };

  // Async adapter open so the macOS window stays responsive during the ~2-4s chip bring-up.
  std::atomic<bool> opening_flag{false};
  std::atomic<bool> open_done{false};
  std::mutex open_err_m;
  std::string open_err_text;
  std::thread open_thread;

  auto start_open = [&]() {
    if (opening_flag.load()) return;
    if (open_thread.joinable()) open_thread.join();
    opening_flag = true;
    open_done = false;
    hud.opening = true;
    hud.open_error.clear();
    open_thread = std::thread([&]() {
      try {
        if (opt.auto_usb3) try_switch_to_usb3();
        radio.open(-1);
        radio.set_diversity(opt.diversity);
        radio.set_gain(opt.gain_db);
        radio.set_comb(opt.comb);
        radio.set_blind_spot_repair(opt.undc);
        radio.set_strips(opt.strips);
        radio.set_watch_rate(opt.rate_msps == 40 ? 1 : 2);
        if (opt.start_mode == "scan") {
          radio.scan(opt.scan_systems);
        } else {
          radio.watch(opt.watch_mhz * 1e6, opt.kind);
        }
        std::lock_guard<std::mutex> lk(open_err_m);
        open_err_text.clear();
      } catch (const std::exception &e) {
        std::lock_guard<std::mutex> lk(open_err_m);
        open_err_text = e.what();
      }
      opening_flag = false;
      open_done = true;
    });
  };

  start_open();

  SDL_Texture *video_tex = nullptr;
  int tex_w = 0, tex_h = 0;

  constexpr int kSnowW = 320, kSnowH = 240;
  SDL_Texture *snow_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, kSnowW, kSnowH);
  if (snow_tex) SDL_SetTextureScaleMode(snow_tex, SDL_SCALEMODE_NEAREST);
  std::vector<uint8_t> snow_buf;
  uint32_t snow_seed = 0x12345678u;

  std::vector<uint8_t> upload_buf;
  uint64_t last_status_ms = 0;
  uint64_t last_snow_ms = 0;
  bool is_fullscreen = opt.fullscreen;
  fpv::ChannelRef cur_ref = opt.ch_ref;
  double cur_gain = opt.gain_db;
  bool running = true;
  std::vector<fpv::HudHitBox> hit_boxes;

  auto persist_config = [&]() {
    if (config_path.empty()) return;
    fpv::UserConfig cfg;
    cfg.has_last_channel = (hud.manual_mhz >= 5080.0 && hud.manual_mhz <= 6165.0);
    cfg.last_mhz = hud.manual_mhz;
    cfg.last_kind = (hud.manual_kind == kp::Kind::Hdz) ? "hdzero" : "analog";
    cfg.diversity = hud.diversity == kp::Diversity::One    ? "one"
                    : hud.diversity == kp::Diversity::Best ? "best"
                                                           : "combine";
    cfg.comb = hud.comb;
    cfg.smooth_lines = hud.smooth_lines;
    cfg.undc = hud.undc;
    cfg.strips = hud.strips;
    cfg.rate_msps = hud.rate_msps;
    cfg.gain_auto = (cur_gain >= kp::Radio::kGainAuto);
    cfg.gain_db = cfg.gain_auto ? 15.0 : cur_gain;
    cfg.hud_visible = hud.visible;
    fpv::save_user_config(config_path, cfg);
  };

  auto tune_channel = [&](fpv::ChannelRef ref, kp::Kind kind) {
    cur_ref = ref;
    hud.manual_kind = kind;
    hud.manual_mhz = ref.mhz();
    hud.manual_ch_name = ref.name();
    if (radio.is_open()) {
      radio.watch(ref.mhz() * 1e6, kind);
    }
    persist_config();
    char msg[96];
    std::snprintf(msg, sizeof(msg), "Tuned %s (%.0f MHz) [%s]",
                  ref.name().c_str(), ref.mhz(), kp::kind_name(kind));
    show_toast(msg);
  };

  auto toggle_scan = [&]() {
    if (!radio.is_open()) return;
    if (hud.status.mode == "scan") {
      radio.stop_scan();
      show_toast("Scan stopped");
    } else {
      radio.scan(opt.scan_systems);
      show_toast("Scanning 5.8 GHz...");
    }
  };

  auto toggle_dvr = [&]() {
    if (dvr.is_recording()) {
      const std::string saved = dvr.current_path();
      dvr.stop();
      const std::string fname = std::filesystem::path(saved).filename().string();
      show_toast("DVR saved: " + fname, 3200);
    } else {
      int w = 0, h = 0;
      {
        std::lock_guard<std::mutex> lk(shared.m);
        w = shared.width;
        h = shared.height;
      }
      if (w <= 0 || h <= 0) {
        show_toast("No video frame yet for DVR");
      } else {
        const std::string ch = !hud.status.watch_name.empty() ? hud.status.watch_name : hud.manual_ch_name;
        const double mhz = hud.status.watch_hz > 0 ? hud.status.watch_hz / 1e6 : hud.manual_mhz;
        const std::string stem = fpv::make_capture_stem(ch, mhz);
        const std::string out_path = (std::filesystem::path(opt.output_dir) / (stem + ".mp4")).string();
        const int fps = (hud.status.std_name == "PAL") ? 50 : 60;
        const std::string aspect = !hud.status.aspect.empty() ? hud.status.aspect : "4:3";
        std::string err;
        if (dvr.start(out_path, w, h, fps, aspect, &err)) {
          show_toast("DVR started -> " + stem + ".mp4", 2600);
        } else {
          show_toast("DVR failed: " + err, 3800);
        }
      }
    }
  };

  auto take_screenshot = [&]() {
    std::vector<uint8_t> snap;
    int w = 0, h = 0;
    {
      std::lock_guard<std::mutex> lk(shared.m);
      w = shared.width;
      h = shared.height;
      if (w > 0 && h > 0 && shared.pixels.size() == static_cast<size_t>(w) * h * 4) {
        snap = shared.pixels;
      }
    }
    if (snap.empty()) {
      show_toast("No video frame yet for screenshot");
    } else {
      const std::string ch = !hud.status.watch_name.empty() ? hud.status.watch_name : hud.manual_ch_name;
      const double mhz = hud.status.watch_hz > 0 ? hud.status.watch_hz / 1e6 : hud.manual_mhz;
      const std::string stem = fpv::make_capture_stem(ch, mhz);
      const std::string out_path = (std::filesystem::path(opt.output_dir) / (stem + ".png")).string();
      std::string err;
      if (fpv::save_png_rgba(out_path, snap.data(), w, h, &err)) {
        show_toast("Screenshot saved: " + stem + ".png", 2800);
      } else {
        show_toast("Screenshot failed: " + err, 3500);
      }
    }
  };

  auto select_pilot = [&](size_t idx) {
    if (!radio.is_open() || idx >= hud.pilots.size()) return;
    const auto &p = hud.pilots[idx];
    cur_ref = fpv::nearest_channel_ref(p.hz / 1e6);
    hud.manual_kind = p.kind;
    hud.manual_mhz = p.hz / 1e6;
    hud.manual_ch_name = p.name.empty() ? cur_ref.name() : p.name;
    radio.watch(p.hz, p.kind);
    persist_config();
    char pb[96];
    std::snprintf(pb, sizeof(pb), "Pilot [%zu] %s %.0f MHz (%s)",
                  idx + 1, hud.manual_ch_name.c_str(), p.hz / 1e6, kp::kind_name(p.kind));
    show_toast(pb);
  };

  while (running) {
    const uint64_t now_ms = SDL_GetTicks();

    // Check async open completion
    if (open_done.exchange(false)) {
      hud.opening = false;
      std::lock_guard<std::mutex> lk(open_err_m);
      hud.open_error = open_err_text;
      if (hud.open_error.empty()) {
        show_toast("Adapter ready");
      }
    }

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      if (ev.type == SDL_EVENT_QUIT) {
        running = false;
      } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
        hud.mouse_x = ev.motion.x;
        hud.mouse_y = ev.motion.y;
      } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button == SDL_BUTTON_LEFT) {
        const float mx = ev.button.x;
        const float my = ev.button.y;
        hud.mouse_x = mx;
        hud.mouse_y = my;
        for (auto it = hit_boxes.rbegin(); it != hit_boxes.rend(); ++it) {
          const auto &hb = *it;
          if (mx >= hb.rect.x && mx <= hb.rect.x + hb.rect.w && my >= hb.rect.y && my <= hb.rect.y + hb.rect.h) {
            switch (hb.action) {
              case fpv::HudAction::None: break;
              case fpv::HudAction::ToggleScan: toggle_scan(); break;
              case fpv::HudAction::TogglePicker: hud.picker_open = !hud.picker_open; break;
              case fpv::HudAction::ClosePicker: hud.picker_open = false; break;
              case fpv::HudAction::ToggleDvr: toggle_dvr(); break;
              case fpv::HudAction::TakeScreenshot: take_screenshot(); break;
              case fpv::HudAction::SelectPilot: select_pilot(static_cast<size_t>(hb.arg0)); break;
              case fpv::HudAction::SelectChannel:
                hud.picker_open = false;
                tune_channel({hb.arg0, hb.arg1}, hud.manual_kind);
                break;
              case fpv::HudAction::SetKindAnalog:
                hud.manual_kind = kp::Kind::Analog;
                if (radio.is_open() && hud.status.mode == "watch") tune_channel(cur_ref, kp::Kind::Analog);
                break;
              case fpv::HudAction::SetKindHdz:
                hud.manual_kind = kp::Kind::Hdz;
                if (radio.is_open() && hud.status.mode == "watch") tune_channel(cur_ref, kp::Kind::Hdz);
                break;
            }
            break;
          }
        }
      } else if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
        const SDL_Keycode key = ev.key.key;
        if (key == SDLK_ESCAPE && hud.picker_open) {
          hud.picker_open = false;
        } else if (key == SDLK_Q || key == SDLK_ESCAPE) {
          running = false;
        } else if (key == SDLK_SPACE || key == SDLK_T) {
          hud.picker_open = !hud.picker_open;
        } else if (key == SDLK_F) {
          is_fullscreen = !is_fullscreen;
          SDL_SetWindowFullscreen(window, is_fullscreen);
        } else if (key == SDLK_H || key == SDLK_TAB) {
          hud.visible = !hud.visible;
          persist_config();
        } else if (key == SDLK_O) {
          if (!opening_flag.load() && !radio.is_open()) {
            start_open();
          }
        } else if (key == SDLK_S) {
          toggle_scan();
        } else if (key == SDLK_UP) {
          fpv::ChannelRef next = cur_ref;
          next.ch = (next.ch + 1) % 8;
          tune_channel(next, hud.manual_kind);
        } else if (key == SDLK_DOWN) {
          fpv::ChannelRef prev = cur_ref;
          prev.ch = (prev.ch + 7) % 8;
          tune_channel(prev, hud.manual_kind);
        } else if (key == SDLK_B) {
          fpv::ChannelRef next = cur_ref;
          next.band = (next.band + 1) % static_cast<int>(fpv::kBands.size());
          tune_channel(next, hud.manual_kind);
        } else if (key == SDLK_M) {
          const kp::Kind next_kind = (hud.manual_kind == kp::Kind::Analog) ? kp::Kind::Hdz : kp::Kind::Analog;
          tune_channel(cur_ref, next_kind);
        } else if (key == SDLK_D) {
          if (hud.diversity == kp::Diversity::Combine) hud.diversity = kp::Diversity::Best;
          else if (hud.diversity == kp::Diversity::Best) hud.diversity = kp::Diversity::One;
          else hud.diversity = kp::Diversity::Combine;
          if (radio.is_open()) {
            radio.set_diversity(hud.diversity);
            if (hud.status.mode == "watch" && hud.status.watch_hz > 0) {
              radio.watch(hud.status.watch_hz, hud.status.watch_kind == "hdzero" ? kp::Kind::Hdz : kp::Kind::Analog);
            }
          }
          persist_config();
          const char *dn = hud.diversity == kp::Diversity::Combine ? "Combine (A+B)"
                           : hud.diversity == kp::Diversity::Best  ? "Best (Auto A/B)"
                                                                   : "Single (Antenna A)";
          show_toast(std::string("Diversity: ") + dn);
        } else if (key == SDLK_C) {
          hud.comb = !hud.comb;
          if (radio.is_open()) {
            radio.set_comb(hud.comb);
            if (hud.status.mode == "watch" && hud.status.watch_kind == "analog" && hud.status.watch_hz > 0) {
              radio.watch(hud.status.watch_hz, kp::Kind::Analog);
            }
          }
          persist_config();
          show_toast(hud.comb ? "Comb filter: ON" : "Comb filter: OFF");
        } else if (key == SDLK_I) {
          hud.smooth_lines = !hud.smooth_lines;
          fpv_set_smooth_lines(hud.smooth_lines);
          persist_config();
          show_toast(hud.smooth_lines ? "Smooth lines (ELA deinterlace): ON" : "Smooth lines: OFF (line-doubled)");
        } else if (key == SDLK_E) {
          hud.rate_msps = (hud.rate_msps == 40) ? 20 : 40;
          if (radio.is_open()) {
            radio.set_watch_rate(hud.rate_msps == 40 ? 1 : 2);
            if (hud.status.mode == "watch" && hud.status.watch_kind == "analog" && hud.status.watch_hz > 0) {
              radio.watch(hud.status.watch_hz, kp::Kind::Analog);
            }
          }
          persist_config();
          show_toast(hud.rate_msps == 40 ? "Analog rate: 40 MS/s (BW40 wide)" : "Analog rate: 20 MS/s (BW20 narrow)");
        } else if (key == SDLK_U) {
          hud.undc = !hud.undc;
          if (radio.is_open()) radio.set_blind_spot_repair(hud.undc);
          persist_config();
          show_toast(hud.undc ? "DC blind-spot repair: ON" : "DC blind-spot repair: OFF");
        } else if (key == SDLK_L) {
          hud.strips = !hud.strips;
          if (radio.is_open()) radio.set_strips(hud.strips);
          persist_config();
          show_toast(hud.strips ? "Low-latency strips: ON" : "Low-latency strips: OFF");
        } else if (key == SDLK_G) {
          cur_gain = (cur_gain >= kp::Radio::kGainAuto) ? 15.0 : kp::Radio::kGainAuto;
          if (radio.is_open()) radio.set_gain(cur_gain);
          persist_config();
          show_toast(cur_gain >= kp::Radio::kGainAuto ? "Gain: AUTO" : "Gain: Fixed 15 dB");
        } else if (key == SDLK_EQUALS || key == SDLK_PLUS || key == SDLK_KP_PLUS) {
          if (cur_gain >= kp::Radio::kGainAuto || cur_gain < 0) cur_gain = 15.0;
          cur_gain = std::min(49.0, cur_gain + 3.0);
          if (radio.is_open()) radio.set_gain(cur_gain);
          persist_config();
          char gb[48];
          std::snprintf(gb, sizeof(gb), "Gain: %.0f dB", cur_gain);
          show_toast(gb);
        } else if (key == SDLK_MINUS || key == SDLK_KP_MINUS) {
          if (cur_gain >= kp::Radio::kGainAuto || cur_gain < 0) cur_gain = 15.0;
          cur_gain = std::max(0.0, cur_gain - 3.0);
          if (radio.is_open()) radio.set_gain(cur_gain);
          persist_config();
          char gb[48];
          std::snprintf(gb, sizeof(gb), "Gain: %.0f dB", cur_gain);
          show_toast(gb);
        } else if (key == SDLK_V) {
          toggle_dvr();
        } else if (key == SDLK_P) {
          take_screenshot();
        } else if (key == SDLK_R) {
          if (radio.is_open() && hud.status.mode == "watch") {
            const std::time_t tt = std::time(nullptr);
            char pref[64];
            std::snprintf(pref, sizeof(pref), "rec-%lld", static_cast<long long>(tt));
            radio.record(5.0, pref);
            show_toast(std::string("Recording 5s IQ -> ") + pref + ".cs16");
          }
        } else if (key >= SDLK_1 && key <= SDLK_9) {
          select_pilot(static_cast<size_t>(key - SDLK_1));
        }
      }
    }

    // Poll radio status every 200 ms
    if (now_ms - last_status_ms >= 200) {
      last_status_ms = now_ms;
      if (radio.is_open()) {
        hud.status = fpv::parse_radio_status(radio.status_json());
        hud.pilots = radio.pilots();
        if (hud.status.mode == "watch" && hud.status.watch_hz > 0) {
          cur_ref = fpv::nearest_channel_ref(hud.status.watch_hz / 1e6);
          hud.manual_mhz = hud.status.watch_hz / 1e6;
          hud.manual_ch_name = hud.status.watch_name.empty() ? cur_ref.name() : hud.status.watch_name;
          hud.manual_kind = hud.status.watch_kind == "hdzero" ? kp::Kind::Hdz : kp::Kind::Analog;
        }
      }
    }

    // Pull new video frame / dirty strip
    bool have_update = false;
    int fw = 0, fh = 0, dy0 = 0, dy1 = 0;
    bool full_ref = false;
    bool frame_fresh = false;
    std::chrono::steady_clock::time_point rx_tp{};
    {
      std::lock_guard<std::mutex> lk(shared.m);
      const auto now_tp = std::chrono::steady_clock::now();
      frame_fresh = shared.seq > 0 &&
                    std::chrono::duration<double>(now_tp - shared.last_rx).count() < 1.5;
      if (shared.dirty && shared.width > 0 && shared.height > 0) {
        fw = shared.width;
        fh = shared.height;
        dy0 = shared.full_refresh ? 0 : shared.dirty_y0;
        dy1 = shared.full_refresh ? fh : shared.dirty_y1;
        full_ref = shared.full_refresh;
        const size_t row_bytes = static_cast<size_t>(fw) * 4;
        const size_t copy_bytes = static_cast<size_t>(dy1 - dy0) * row_bytes;
        upload_buf.resize(copy_bytes);
        std::memcpy(upload_buf.data(), shared.pixels.data() + static_cast<size_t>(dy0) * row_bytes, copy_bytes);
        shared.dirty = false;
        shared.full_refresh = false;
        have_update = true;
        rx_tp = shared.last_rx;
      }
    }

    if (have_update) {
      if (!video_tex || tex_w != fw || tex_h != fh) {
        if (video_tex) SDL_DestroyTexture(video_tex);
        video_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, fw, fh);
        if (video_tex) SDL_SetTextureScaleMode(video_tex, SDL_SCALEMODE_LINEAR);
        tex_w = fw;
        tex_h = fh;
        full_ref = true;
      }
      if (video_tex) {
        const int pitch = fw * 4;
        if (full_ref && dy0 == 0 && dy1 == fh) {
          SDL_UpdateTexture(video_tex, nullptr, upload_buf.data(), pitch);
        } else if (dy1 > dy0) {
          const SDL_Rect rc{0, dy0, fw, dy1 - dy0};
          SDL_UpdateTexture(video_tex, &rc, upload_buf.data(), pitch);
        }
        const double disp_ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rx_tp).count();
        radio.note_display(disp_ms);
      }
    }

    hud.has_video_frame = frame_fresh && video_tex != nullptr;
    hud.frame_w = tex_w;
    hud.frame_h = tex_h;
    hud.dvr_recording = dvr.is_recording();
    hud.dvr_elapsed_s = dvr.elapsed_s();

    // Render
    int out_w = 1024, out_h = 768;
    int win_w = 1024, win_h = 768;
    SDL_GetCurrentRenderOutputSize(renderer, &out_w, &out_h);
    SDL_GetWindowSize(window, &win_w, &win_h);
    const float dpi = (win_w > 0) ? static_cast<float>(out_w) / static_cast<float>(win_w) : 1.0f;

    SDL_SetRenderDrawColor(renderer, 6, 8, 12, 255);
    SDL_RenderClear(renderer);

    if (hud.has_video_frame) {
      float aspect = 4.0f / 3.0f;
      if (hud.status.aspect == "16:9") aspect = 16.0f / 9.0f;
      else if (hud.status.aspect == "4:3") aspect = 4.0f / 3.0f;
      else if (hud.status.watch_kind == "hdzero" && tex_w > 0 && tex_h > 0) {
        aspect = static_cast<float>(tex_w) / static_cast<float>(tex_h);
      }
      const SDL_FRect dst = fit_aspect(out_w, out_h, aspect);
      SDL_RenderTexture(renderer, video_tex, nullptr, &dst);
    } else if (snow_tex) {
      if (now_ms - last_snow_ms >= 33) {
        last_snow_ms = now_ms;
        fill_snow(snow_buf, kSnowW, kSnowH, snow_seed);
        SDL_UpdateTexture(snow_tex, nullptr, snow_buf.data(), kSnowW * 4);
      }
      SDL_RenderTexture(renderer, snow_tex, nullptr, nullptr);
    }

    fpv::render_hud(renderer, win_w, win_h, dpi, hud, now_ms, &hit_boxes);
    SDL_RenderPresent(renderer);

    // Avoid busy-spinning when no frames are coming in
    if (!have_update) SDL_Delay(4);
  }

  persist_config();
  dvr.stop();
  if (open_thread.joinable()) open_thread.join();
  radio.close();
  if (video_tex) SDL_DestroyTexture(video_tex);
  if (snow_tex) SDL_DestroyTexture(snow_tex);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  return 0;
}
