# SPDX-License-Identifier: GPL-2.0-only
cmake_minimum_required(VERSION 3.22)
project(fpv_display C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(FPV_BUILD_CLI_TOOLS "Also build kepyur desktop CLI tools (kp_live, kp_replay)" ON)
option(FPV_FETCH_SDL3 "Fetch SDL3 via FetchContent if not installed on the system" OFF)

set(KEPYUR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/kepyur")
set(WSDR_DIR "${KEPYUR_DIR}/third_party/wifi-sdr")
set(DEVOURER_DIR "${WSDR_DIR}/external/devourer")

if(NOT EXISTS "${DEVOURER_DIR}/CMakeLists.txt")
  message(FATAL_ERROR
    "Submodules not initialized. Run:\n"
    "  git submodule update --init third_party/kepyur\n"
    "  git -C third_party/kepyur submodule update --init third_party/wifi-sdr\n"
    "  git -C third_party/kepyur/third_party/wifi-sdr submodule update --init external/devourer")
endif()

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(PkgConfig REQUIRED)

# Locate SDL3: prefer CMake config (vcpkg / custom install), then pkg-config (Homebrew / Linux), then optional FetchContent.
find_package(SDL3 CONFIG QUIET)
if(TARGET SDL3::SDL3)
  set(FPV_SDL3_TARGET SDL3::SDL3)
else()
  pkg_check_modules(SDL3 QUIET IMPORTED_TARGET sdl3)
  if(TARGET PkgConfig::SDL3)
    set(FPV_SDL3_TARGET PkgConfig::SDL3)
  elseif(FPV_FETCH_SDL3)
    include(FetchContent)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
      SDL3
      GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
      GIT_TAG release-3.2.10
      GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(SDL3)
    set(FPV_SDL3_TARGET SDL3::SDL3)
  else()
    message(FATAL_ERROR
      "SDL3 not found. Install SDL3 (e.g. 'brew install sdl3') or pass -DFPV_FETCH_SDL3=ON.")
  endif()
endif()

# ---- 1. devourer (RTL8822B / 8822C / 8822E only) ----
foreach(opt JAGUAR1 8814 JAGUAR2_8821C 8733B KESTREL_8852B KESTREL_8852C)
  set(DEVOURER_${opt} OFF CACHE BOOL "" FORCE)
endforeach()
foreach(opt JAGUAR2_8822B JAGUAR3_8822C JAGUAR3_8822E)
  set(DEVOURER_${opt} ON CACHE BOOL "" FORCE)
endforeach()
add_subdirectory("${DEVOURER_DIR}" devourer EXCLUDE_FROM_ALL)

# ---- 2. On-chip MIPS16e2 RX streamer headers (stream8822b.h, stream8822c.h) ----
find_program(MIPS_AS mipsel-linux-gnu-as)
find_program(MIPS_LD mipsel-linux-gnu-ld)
find_program(MIPS_OBJCOPY mipsel-linux-gnu-objcopy)
find_program(XXD xxd)

set(PREBUILT_FW_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated/wsdr_fw" CACHE PATH "Pre-generated MIPS16e2 firmware header directory")
if(MIPS_AS AND MIPS_LD AND MIPS_OBJCOPY AND XXD)
  set(WSDR_FW_INCLUDE "${CMAKE_CURRENT_BINARY_DIR}/wsdr_fw")
  file(MAKE_DIRECTORY "${WSDR_FW_INCLUDE}")
  set(WSDR_FW_HEADERS)
  function(fpv_add_fw name text_addr src_dir)
    set(src "${src_dir}/${name}.S")
    add_custom_command(
      OUTPUT "${WSDR_FW_INCLUDE}/${name}.h"
      COMMAND ${MIPS_AS} -EL -march=mips32r2 -mips16 -mmips16e2 "${src}" -o "${WSDR_FW_INCLUDE}/${name}.o"
      COMMAND ${MIPS_LD} -EL -Ttext=${text_addr} -e _start -o "${WSDR_FW_INCLUDE}/${name}.elf" "${WSDR_FW_INCLUDE}/${name}.o"
      COMMAND ${MIPS_OBJCOPY} -O binary -j .text "${WSDR_FW_INCLUDE}/${name}.elf" "${WSDR_FW_INCLUDE}/${name}.bin"
      COMMAND ${CMAKE_COMMAND} -E chdir "${WSDR_FW_INCLUDE}" ${XXD} -i "${name}.bin" "${name}.h"
      DEPENDS "${src}"
      COMMENT "Assembling MIPS16e2 ${name} @ ${text_addr}")
    list(APPEND WSDR_FW_HEADERS "${WSDR_FW_INCLUDE}/${name}.h")
    set(WSDR_FW_HEADERS "${WSDR_FW_HEADERS}" PARENT_SCOPE)
  endfunction()
  fpv_add_fw(stream8822b 0x80000230 "${CMAKE_CURRENT_SOURCE_DIR}/src/fw")
  fpv_add_fw(stream8822c 0x8003003c "${WSDR_DIR}/src/fw")
  add_custom_target(wsdr_fw DEPENDS ${WSDR_FW_HEADERS})
  message(STATUS "fpv-display: assembling MIPS16e2 firmware locally with ${MIPS_AS}")
elseif(EXISTS "${PREBUILT_FW_DIR}/stream8822b.h" AND EXISTS "${PREBUILT_FW_DIR}/stream8822c.h")
  set(WSDR_FW_INCLUDE "${PREBUILT_FW_DIR}")
  add_custom_target(wsdr_fw)
  message(STATUS "fpv-display: using pre-generated MIPS16e2 firmware headers from ${WSDR_FW_INCLUDE}")
else()
  message(FATAL_ERROR
    "MIPS16e2 firmware headers (stream8822b.h, stream8822c.h) not found and mipsel-linux-gnu-as is not installed.\n"
    "Generate them once with:\n"
    "  ./scripts/gen-mips-fw.sh")
endif()

# ---- 3. Runtime hooks + wsdrcore (RX subset of wifi-sdr) ----
add_library(fpv_hooks STATIC "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/picture_hooks.cpp")
target_include_directories(fpv_hooks PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/platform")
target_compile_options(fpv_hooks PRIVATE -O2 -Wall -Wextra)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/patched")

file(READ "${WSDR_DIR}/src/receiver.cpp" _RECEIVER_SRC)
string(REPLACE
  "c.drop_late = true;"
  "c.drop_late = true; c.pkt_timeout_ms = fpv_usb_pkt_timeout_ms();"
  _RECEIVER_PATCHED "${_RECEIVER_SRC}")
set(PATCHED_RECEIVER "${CMAKE_CURRENT_BINARY_DIR}/patched/receiver.cpp")
file(CONFIGURE OUTPUT "${PATCHED_RECEIVER}" CONTENT "${_RECEIVER_PATCHED}" @ONLY)

add_library(wsdrcore STATIC
  "${WSDR_DIR}/src/rtlreg.cpp"
  "${WSDR_DIR}/src/session.cpp"
  "${WSDR_DIR}/src/la88xx.cpp"
  "${WSDR_DIR}/src/cpu88xx.cpp"
  "${WSDR_DIR}/src/c2h88xx.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/wsdr_unwedge/bank_assembler.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/src/wsdr_unwedge/stream88xx.cpp"
  "${WSDR_DIR}/src/cpu8822c.cpp"
  "${WSDR_DIR}/src/stream_cu.cpp"
  "${PATCHED_RECEIVER}"
  "${WSDR_DIR}/src/usbmode.cpp"
)
target_include_directories(wsdrcore PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/src/wsdr_unwedge"
  "${WSDR_DIR}/src"
  "${DEVOURER_DIR}/examples/common"
  "${WSDR_FW_INCLUDE}"
)
target_link_libraries(wsdrcore PUBLIC devourer fpv_hooks)
add_dependencies(wsdrcore wsdr_fw)
target_compile_options(wsdrcore PRIVATE -O2 -Wall -Wextra)
set_source_files_properties("${PATCHED_RECEIVER}" PROPERTIES
  COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/picture_hooks.h")

# ---- 4. kepyur DSP (analog NTSC/PAL + HDZero) ----
include("${KEPYUR_DIR}/native/dsp/sources.cmake")
file(READ "${KEPYUR_DIR}/native/dsp/video.cpp" _VIDEO_SRC)
string(REPLACE
  "  void push_block(const float *d, size_t cnt, double t_end) {\n    blk_end = n + cnt;\n    blk_t = t_end;"
  "  void push_block(const float *d, size_t cnt, double t_end) {\n    blk_end = n + cnt;\n    blk_t = t_end;\n    if (const uint32_t bad_n = fpv_take_decode_bad_prefix(); bad_n > 0 && !fpv_conceal_disabled()) {\n      const uint64_t end_bad = n + std::min<uint64_t>(bad_n, cnt);\n      bad_spans[bad_span_pos & 15] = {n, end_bad};\n      bad_span_pos++;\n    }"
  _VIDEO_PATCHED "${_VIDEO_SRC}")
string(REPLACE
  "  std::vector<uint8_t> fieldA, fieldB, frame;"
  "  std::vector<uint8_t> fieldA, fieldB, frame;\n  struct BadSpan { uint64_t a = 0, b = 0; };\n  BadSpan bad_spans[16]{};\n  size_t bad_span_pos = 0;\n  bool field_valid[2] = {false, false};\n  std::vector<uint8_t> line_bad_flags;\n  std::vector<uint32_t> scratch_row;\n  bool span_overlaps(double s0, double s1) const {\n    if (s1 <= s0 || s1 <= 0.0) return false;\n    const uint64_t lo = s0 > 0.0 ? static_cast<uint64_t>(s0) : 0ULL;\n    const uint64_t hi = static_cast<uint64_t>(s1);\n    for (const auto &sp : bad_spans) {\n      if (sp.b > sp.a && lo < sp.b && hi > sp.a) return true;\n    }\n    return false;\n  }\n  bool row_contaminated(int64_t k, int lag) const {\n    for (int dk = -lag; dk <= lag; dk++) {\n      const int64_t kk = k + dk;\n      if (kk >= 0 && kk < static_cast<int64_t>(line_bad_flags.size()) && line_bad_flags[static_cast<size_t>(kk)]) return true;\n    }\n    return false;\n  }"
  _VIDEO_PATCHED "${_VIDEO_PATCHED}")
string(REPLACE
  "    frame.assign(static_cast<size_t>(o.width) * s.window.frame_lines() * 4, 0);\n    row_t.assign(s.window.lines, 0);"
  "    frame.assign(static_cast<size_t>(o.width) * s.window.frame_lines() * 4, 0);\n    row_t.assign(s.window.lines, 0);\n    field_valid[0] = field_valid[1] = false;\n    for (auto &sp : bad_spans) sp = {};\n    bad_span_pos = 0;\n    line_bad_flags.assign(static_cast<size_t>(s.window.lines), 0);\n    scratch_row.assign(static_cast<size_t>(o.width), 0);"
  _VIDEO_PATCHED "${_VIDEO_PATCHED}")
string(REPLACE
  "    haveA = haveB = false;\n    recent_n = recent_locked = recent_pos = 0;"
  "    haveA = haveB = false;\n    field_valid[0] = field_valid[1] = false;\n    for (auto &sp : bad_spans) sp = {};\n    bad_span_pos = 0;\n    std::fill(line_bad_flags.begin(), line_bad_flags.end(), 0);\n    recent_n = recent_locked = recent_pos = 0;"
  _VIDEO_PATCHED "${_VIDEO_PATCHED}")
string(REPLACE
  "    const bool picture = in_picture(l.k);\n    if (picture && locked && !own && !hold.holding()) levels.measure(R, ls);\n    if (comb) comb_line(l, picture, locked);\n    else if (picture) notch_line(l, locked);"
  "    const bool picture = in_picture(l.k);\n    const bool cur_bad = span_overlaps(ls - 64.0, ls + T + 64.0);\n    if (picture && l.k >= 0 && static_cast<size_t>(l.k) < line_bad_flags.size()) line_bad_flags[static_cast<size_t>(l.k)] = cur_bad ? 1 : 0;\n    if (picture && locked && !own && !hold.holding() && !cur_bad) levels.measure(R, ls);\n    if (comb) comb_line(l, picture, locked);\n    else if (picture) notch_line(l, locked);"
  _VIDEO_PATCHED "${_VIDEO_PATCHED}")
string(REPLACE
  "    drawer.draw(field_row(l.k), R, l, DrawParams{levels.sign, lv.tip, lv.blank, filt.cdel()});\n    row_drawn(l.k);"
  "    const bool hold_row = !fpv_conceal_disabled() && (cur_field == 0 || cur_field == 1) && field_valid[cur_field] && l.k >= 0 && static_cast<size_t>(l.k) < line_bad_flags.size() && line_bad_flags[static_cast<size_t>(l.k)];\n    uint32_t *dst = hold_row ? scratch_row.data() : field_row(l.k);\n    drawer.draw(dst, R, l, DrawParams{levels.sign, lv.tip, lv.blank, filt.cdel()});\n    if (hold_row) fpv_note_concealed_rows(1);\n    row_drawn(l.k);"
  _VIDEO_PATCHED "${_VIDEO_PATCHED}")
string(REPLACE
  "    const int64_t above = l.k - sep.lag();\n    if (in_picture(above) && sep.draw(field_row(above))) row_drawn(above);"
  "    const int64_t above = l.k - sep.lag();\n    if (in_picture(above)) {\n      const bool hold_row = !fpv_conceal_disabled() && (cur_field == 0 || cur_field == 1) && field_valid[cur_field] && row_contaminated(above, sep.lag());\n      uint32_t *dst = hold_row ? scratch_row.data() : field_row(above);\n      if (sep.draw(dst)) {\n        if (hold_row) fpv_note_concealed_rows(1);\n        row_drawn(above);\n      }\n    }"
  _VIDEO_PATCHED "${_VIDEO_PATCHED}")
string(REPLACE
  "    std::fill(row_t.begin(), row_t.end(), 0);\n  }"
  "    std::fill(row_t.begin(), row_t.end(), 0);\n    std::fill(line_bad_flags.begin(), line_bad_flags.end(), 0);\n  }"
  _VIDEO_PATCHED "${_VIDEO_PATCHED}")
string(REPLACE
  "    if (cur_field == 0) haveA = true;\n    if (cur_field == 1) haveB = true;"
  "    if (cur_field == 0) { haveA = true; field_valid[0] = true; }\n    if (cur_field == 1) { haveB = true; field_valid[1] = true; }"
  _VIDEO_PATCHED "${_VIDEO_PATCHED}")
set(PATCHED_VIDEO "${CMAKE_CURRENT_BINARY_DIR}/patched/video.cpp")
file(CONFIGURE OUTPUT "${PATCHED_VIDEO}" CONTENT "${_VIDEO_PATCHED}" @ONLY)
list(REMOVE_ITEM KEPYUR_DSP_SOURCES "${KEPYUR_DIR}/native/dsp/video.cpp")
list(APPEND KEPYUR_DSP_SOURCES "${PATCHED_VIDEO}")

add_library(kepyur_dsp STATIC ${KEPYUR_DSP_SOURCES})
target_include_directories(kepyur_dsp PUBLIC "${KEPYUR_DIR}/native/dsp")
target_link_libraries(kepyur_dsp PUBLIC fpv_hooks)
target_compile_options(kepyur_dsp PRIVATE -O3 -ffast-math -Wall -Wextra)
set_source_files_properties("${PATCHED_VIDEO}" PROPERTIES
  COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/picture_hooks.h")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  target_compile_options(kepyur_dsp PRIVATE -mavx2 -mfma)
endif()

set(HDZ_DSP_DIR "${KEPYUR_DIR}/native/dsp/hdz")
set(HDZ_DSP_SOURCES
  "${HDZ_DSP_DIR}/tables.cpp"
  "${HDZ_DSP_DIR}/blocks.cpp"
  "${HDZ_DSP_DIR}/resample.cpp"
  "${HDZ_DSP_DIR}/fft.cpp"
  "${HDZ_DSP_DIR}/frontend.cpp"
  "${HDZ_DSP_DIR}/datalink.cpp"
  "${HDZ_DSP_DIR}/hdz.cpp"
  "${HDZ_DSP_DIR}/select.cpp"
)
add_library(hdz_dsp STATIC ${HDZ_DSP_SOURCES})
target_include_directories(hdz_dsp PUBLIC "${HDZ_DSP_DIR}")
target_compile_options(hdz_dsp PRIVATE -O3 -ffast-math -Wall -Wextra)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  target_compile_options(hdz_dsp PRIVATE -mavx2 -mfma)
endif()

# ---- 5. kepyur Radio (with macOS/non-Linux platform layer) ----
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(CORES_SRC "${KEPYUR_DIR}/native/radio/cores.cpp")
else()
  set(CORES_SRC "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/cores_platform.cpp")
endif()

# Inject smooth_lines, USB target, depth, and fallback hooks into build-dir copies so third_party/kepyur stays untouched.
file(READ "${KEPYUR_DIR}/native/radio/watch_analog.cpp" _WATCH_ANALOG_SRC)
string(REPLACE
  ".comb = _watch_comb.load(), .strips = _strips.load()"
  ".comb = _watch_comb.load(), .smooth_lines = fpv_smooth_lines_enabled(), .strips = _strips.load()"
  _WATCH_ANALOG_PATCHED "${_WATCH_ANALOG_SRC}")
string(REPLACE
  "if (_fe_fs != 40e6 || !_faults.unstable(t)) return false;"
  "if (!fpv_allow_rate_fallback() || _fe_fs != 40e6 || !_faults.unstable(t)) return false;"
  _WATCH_ANALOG_PATCHED "${_WATCH_ANALOG_PATCHED}")
string(REPLACE
  "constexpr double kSnrSpan = 8e6;"
  "constexpr double kSnrSpan = 8e6;\nstd::deque<uint32_t> g_fpv_bad_q;\nvoid fpv_bad_q_push(size_t dq_sz, uint32_t bad_n) {\n  while (g_fpv_bad_q.size() > dq_sz) g_fpv_bad_q.pop_front();\n  while (g_fpv_bad_q.size() < dq_sz) g_fpv_bad_q.push_back(0);\n  g_fpv_bad_q.push_back(bad_n);\n}\nuint32_t fpv_bad_q_pop(size_t dq_sz) {\n  while (g_fpv_bad_q.size() > dq_sz) g_fpv_bad_q.pop_front();\n  if (g_fpv_bad_q.size() == dq_sz && !g_fpv_bad_q.empty()) {\n    const uint32_t v = g_fpv_bad_q.front();\n    g_fpv_bad_q.pop_front();\n    return v;\n  }\n  return 0;\n}"
  _WATCH_ANALOG_PATCHED "${_WATCH_ANALOG_PATCHED}")
string(REPLACE
  "  _gen_seen = b.gen;\n  unpack(b, _iq, _combiner ? &_iq_b : nullptr);"
  "  _gen_seen = b.gen;\n  thread_local fpv::DropoutConcealer fpv_concealer;\n  thread_local bool fpv_post_gap_seam = false;\n  fpv_concealer.sync_stream(_fe.get(), b.gen);\n  const bool fpv_is_gap = fpv::DropoutConcealer::is_zero_bank(b.data);\n  std::vector<float> d;\n  {\n    std::lock_guard<std::mutex> l(_dqm);\n    if (!_dpool.empty()) {\n      d = std::move(_dpool.back());\n      _dpool.pop_back();\n    }\n  }\n  if (fpv_is_gap) {\n    fpv_post_gap_seam = true;\n    DecoderStats fpv_st;\n    {\n      std::lock_guard<std::mutex> l(_m);\n      fpv_st = _vstats;\n    }\n    if (fpv_concealer.try_conceal(fpv_st, _fe->fs_demod(), b.fs, b.data.size(), d)) {\n      {\n        std::lock_guard<std::mutex> l(_dqm);\n        if (_dq.size() >= 128) {\n          _dpool.push_back(std::move(_dq.front().d));\n          _dq.pop_front();\n          _ddropped++;\n        }\n        fpv_bad_q_push(_dq.size(), static_cast<uint32_t>(d.size()));\n        const auto t_done = Clock::now();\n        _dq.push_back(DBlock{_fe, std::move(d), std::chrono::duration<float, std::milli>(t_in - b.t).count(),\n                             std::chrono::duration<float, std::milli>(t_done - t_in).count(), t_done});\n      }\n      _dqcv.notify_one();\n      return;\n    }\n  }\n  unpack(b, _iq, _combiner ? &_iq_b : nullptr);"
  _WATCH_ANALOG_PATCHED "${_WATCH_ANALOG_PATCHED}")
string(REPLACE
  "  std::vector<float> d;\n  {\n    std::lock_guard<std::mutex> l(_dqm);\n    if (!_dpool.empty()) {\n      d = std::move(_dpool.back());\n      _dpool.pop_back();\n    }\n  }\n  _fe->demod(_iq.data(), _iq.size(), d);"
  "  _fe->demod(_iq.data(), _iq.size(), d);\n  uint32_t fpv_bad_n = 0;\n  if (fpv_is_gap) {\n    fpv_bad_n = static_cast<uint32_t>(d.size());\n  } else {\n    fpv_concealer.push_clean(d);\n    if (fpv_post_gap_seam) {\n      fpv_bad_n = 256u;\n      fpv_post_gap_seam = false;\n    }\n  }"
  _WATCH_ANALOG_PATCHED "${_WATCH_ANALOG_PATCHED}")
string(REPLACE
  "    const auto t_done = Clock::now();\n    _dq.push_back(DBlock{_fe, std::move(d), std::chrono::duration<float, std::milli>(t_in - b.t).count(),\n                         std::chrono::duration<float, std::milli>(t_done - t_in).count(), t_done});"
  "    fpv_bad_q_push(_dq.size(), fpv_bad_n);\n    const auto t_done = Clock::now();\n    _dq.push_back(DBlock{_fe, std::move(d), std::chrono::duration<float, std::milli>(t_in - b.t).count(),\n                         std::chrono::duration<float, std::milli>(t_done - t_in).count(), t_done});"
  _WATCH_ANALOG_PATCHED "${_WATCH_ANALOG_PATCHED}")
string(REPLACE
  "      blk = std::move(_dq.front());\n      _dq.pop_front();\n    }\n    const auto ta = Clock::now();"
  "      const uint32_t fpv_dec_bad = fpv_bad_q_pop(_dq.size());\n      blk = std::move(_dq.front());\n      _dq.pop_front();\n      fpv_set_decode_bad_prefix(fpv_dec_bad);\n    }\n    const auto ta = Clock::now();"
  _WATCH_ANALOG_PATCHED "${_WATCH_ANALOG_PATCHED}")
set(PATCHED_WATCH_ANALOG "${CMAKE_CURRENT_BINARY_DIR}/patched/watch_analog.cpp")

file(READ "${KEPYUR_DIR}/native/radio/radio.cpp" _RADIO_SRC)
string(REPLACE
  "rx->open(wsdr::kPid8812bu, s, -1, {}, fd);"
  "rx->open(fpv_target_usb_pid(), s, fpv_target_usb_bus(), fpv_target_usb_port(), fd);"
  _RADIO_PATCHED "${_RADIO_SRC}")
string(REPLACE
  "s.depth = 768;"
  "s.depth = fpv_usb_depth();"
  _RADIO_PATCHED "${_RADIO_PATCHED}")
if(WIN32)
  string(REPLACE
    "#include <sys/resource.h>"
    "// #include <sys/resource.h> (shimmed by win32_compat.h)"
    _RADIO_PATCHED "${_RADIO_PATCHED}")
endif()
set(PATCHED_RADIO "${CMAKE_CURRENT_BINARY_DIR}/patched/radio.cpp")

# Prevent near-field 0 dB <-> 15 dB auto-gain oscillation on RTL8822B (where the LNA step
# between 0 dB and 15 dB is ~22x rather than 5.62x, causing repeated clipping and hsync loss).
file(READ "${KEPYUR_DIR}/native/radio/rules.cpp" _RULES_SRC)
string(REPLACE
  "c.calm_n = !clipped && c.size * high_over_low() < c.margin * c.clip_size ? c.calm_n + 1 : 0;"
  "c.calm_n = !clipped && c.size * 18.0f < c.margin * c.clip_size ? c.calm_n + 1 : 0;"
  _RULES_PATCHED "${_RULES_SRC}")
string(REPLACE
  "if (c.calm_n < kUpMs / kWindowMs) return false;"
  "if (c.calm_n < (kUpMs * 5) / kWindowMs) return false;"
  _RULES_PATCHED "${_RULES_PATCHED}")
set(PATCHED_RULES "${CMAKE_CURRENT_BINARY_DIR}/patched/rules.cpp")

file(CONFIGURE OUTPUT "${PATCHED_WATCH_ANALOG}" CONTENT "${_WATCH_ANALOG_PATCHED}" @ONLY)
file(CONFIGURE OUTPUT "${PATCHED_RADIO}" CONTENT "${_RADIO_PATCHED}" @ONLY)
file(CONFIGURE OUTPUT "${PATCHED_RULES}" CONTENT "${_RULES_PATCHED}" @ONLY)

add_library(kepyur_radio STATIC
  "${PATCHED_RADIO}"
  "${PATCHED_WATCH_ANALOG}"
  "${KEPYUR_DIR}/native/radio/watch_hdz.cpp"
  "${PATCHED_RULES}"
  "${KEPYUR_DIR}/native/radio/blind_spot_repair.cpp"
  "${CORES_SRC}"
)
target_include_directories(kepyur_radio PUBLIC "${KEPYUR_DIR}/native/radio")
target_link_libraries(kepyur_radio PUBLIC kepyur_dsp hdz_dsp wsdrcore fpv_hooks Threads::Threads)
target_compile_options(kepyur_radio PRIVATE -O3 -Wall -Wextra)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
  target_compile_options(kepyur_radio PRIVATE -mavx2 -mfma)
endif()
set_source_files_properties("${PATCHED_WATCH_ANALOG}" PROPERTIES
  COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/picture_hooks.h;-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/dropout_conceal.h")
if(APPLE)
  set_source_files_properties("${PATCHED_RADIO}" PROPERTIES
    COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/macos_compat.h;-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/picture_hooks.h")
elseif(WIN32)
  set_source_files_properties("${PATCHED_RADIO}" PROPERTIES
    COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win32_compat.h;-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/picture_hooks.h")
else()
  set_source_files_properties("${PATCHED_RADIO}" PROPERTIES
    COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/picture_hooks.h")
endif()

# ---- 6. fpv-display (SDL3 Native macOS / Cross-platform FPV Viewer) ----
add_executable(fpv-display
  src/main.cpp
  src/hud.cpp
  src/status_parse.cpp
  src/recorder.cpp
  src/config.cpp
  src/usb_devices.cpp
)
target_include_directories(fpv-display PRIVATE src)
target_link_libraries(fpv-display PRIVATE kepyur_radio ${FPV_SDL3_TARGET} ZLIB::ZLIB Threads::Threads)
if(WIN32)
  target_link_libraries(fpv-display PRIVATE winmm)
endif()
target_compile_options(fpv-display PRIVATE -O2 -Wall -Wextra)

# ---- 7. Optional CLI diagnostic tools ----
if(FPV_BUILD_CLI_TOOLS)
  add_executable(kp_live "${KEPYUR_DIR}/native/tools/kp_live.cpp")
  target_link_libraries(kp_live PRIVATE kepyur_radio Threads::Threads)
  target_compile_options(kp_live PRIVATE -O2 -Wall)

  add_executable(kp_replay "${KEPYUR_DIR}/native/tools/kp_replay.cpp")
  target_link_libraries(kp_replay PRIVATE kepyur_dsp)
  target_compile_options(kp_replay PRIVATE -O2 -Wall)

  add_executable(wsdr_usbmode "${WSDR_DIR}/src/wsdr_usbmode.cpp")
  target_link_libraries(wsdr_usbmode PRIVATE wsdrcore)
  target_compile_options(wsdr_usbmode PRIVATE -O2 -Wall)
endif()

# ---- 8. Unit tests (no hardware required) ----
enable_testing()
add_executable(fpv_unit_tests
  tests/unit_tests.cpp
  src/status_parse.cpp
  src/recorder.cpp
  src/config.cpp
  src/usb_devices.cpp
)
target_include_directories(fpv_unit_tests PRIVATE src)
target_link_libraries(fpv_unit_tests PRIVATE kepyur_radio ZLIB::ZLIB Threads::Threads)
target_compile_options(fpv_unit_tests PRIVATE -O2 -Wall -Wextra -UNDEBUG)
add_test(NAME fpv_unit_tests COMMAND fpv_unit_tests)
