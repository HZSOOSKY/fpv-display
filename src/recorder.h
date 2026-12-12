// SPDX-License-Identifier: GPL-2.0-only
// Zero-dependency (zlib + ffmpeg pipe) PNG screenshot and MP4 DVR video recorder.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fpv {

// Returns default user capture directory (~/Movies/FPV-Display on macOS, ~/Videos/FPV-Display elsewhere).
std::string default_capture_dir();

// Build a timestamped filename stem like "fpv_20261212_191000_F3_5780MHz".
std::string make_capture_stem(const std::string &ch_name, double mhz);

// Write an RGBA32 buffer (width * height * 4 bytes) as a standards-compliant PNG file.
bool save_png_rgba(const std::string &path, const uint8_t *rgba, int width, int height, std::string *err = nullptr);

// Locate an ffmpeg executable (checking FPV_FFMPEG, PATH, and standard Homebrew paths for macOS .app bundles).
std::string find_ffmpeg();

class DvrRecorder {
 public:
  DvrRecorder() = default;
  ~DvrRecorder();
  DvrRecorder(const DvrRecorder &) = delete;
  DvrRecorder &operator=(const DvrRecorder &) = delete;

  // Start MP4 recording of fixed-size RGBA32 frames. Returns false with err set if ffmpeg is missing or fails.
  bool start(const std::string &path, int width, int height, int fps, const std::string &aspect,
             std::string *err = nullptr);

  // Stop recording and finalize the MP4 container cleanly.
  void stop();

  // Enqueue a complete RGBA32 frame (non-blocking: drops oldest frame if encoder falls behind).
  // If frame dimensions change mid-recording, stops the current take cleanly.
  void push_frame(const uint8_t *rgba, int width, int height);

  bool is_recording() const { return _active.load(std::memory_order_relaxed); }
  double elapsed_s() const;
  uint64_t frames_written() const { return _written.load(std::memory_order_relaxed); }
  uint64_t frames_dropped() const { return _dropped.load(std::memory_order_relaxed); }
  std::string current_path() const;
  std::string last_error() const;

 private:
  void worker_loop();

  mutable std::mutex _m;
  std::condition_variable _cv;
  std::deque<std::vector<uint8_t>> _queue;
  std::vector<std::vector<uint8_t>> _pool;
  static constexpr size_t kMaxQueue = 30;

  FILE *_pipe = nullptr;
  std::thread _worker;
  std::atomic<bool> _active{false};
  std::atomic<bool> _stop_req{false};
  std::atomic<uint64_t> _written{0};
  std::atomic<uint64_t> _dropped{0};

  int _w = 0;
  int _h = 0;
  std::string _path;
  std::string _last_error;
  std::chrono::steady_clock::time_point _t0{};
};

}  // namespace fpv
