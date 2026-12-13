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
add_library(kepyur_dsp STATIC ${KEPYUR_DSP_SOURCES})
target_include_directories(kepyur_dsp PUBLIC "${KEPYUR_DIR}/native/dsp")
target_compile_options(kepyur_dsp PRIVATE -O3 -ffast-math -Wall -Wextra)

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
set(PATCHED_RADIO "${CMAKE_CURRENT_BINARY_DIR}/patched/radio.cpp")

file(CONFIGURE OUTPUT "${PATCHED_WATCH_ANALOG}" CONTENT "${_WATCH_ANALOG_PATCHED}" @ONLY)
file(CONFIGURE OUTPUT "${PATCHED_RADIO}" CONTENT "${_RADIO_PATCHED}" @ONLY)

add_library(kepyur_radio STATIC
  "${PATCHED_RADIO}"
  "${PATCHED_WATCH_ANALOG}"
  "${KEPYUR_DIR}/native/radio/watch_hdz.cpp"
  "${KEPYUR_DIR}/native/radio/rules.cpp"
  "${KEPYUR_DIR}/native/radio/blind_spot_repair.cpp"
  "${CORES_SRC}"
)
target_include_directories(kepyur_radio PUBLIC "${KEPYUR_DIR}/native/radio")
target_link_libraries(kepyur_radio PUBLIC kepyur_dsp hdz_dsp wsdrcore fpv_hooks Threads::Threads)
target_compile_options(kepyur_radio PRIVATE -O2 -Wall -Wextra)
set_source_files_properties("${PATCHED_WATCH_ANALOG}" PROPERTIES
  COMPILE_OPTIONS "-include;${CMAKE_CURRENT_SOURCE_DIR}/src/platform/picture_hooks.h")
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
