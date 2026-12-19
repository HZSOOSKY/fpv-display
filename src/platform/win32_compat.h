// SPDX-License-Identifier: GPL-2.0-only
// Windows (MinGW) compatibility shim for kepyur's POSIX thread priority call in radio.cpp.
#pragma once
#ifdef _WIN32
#include <windows.h>

#include "win32_rt.h"

#ifndef PRIO_PROCESS
#define PRIO_PROCESS 0
#endif

static inline int gettid() {
  return static_cast<int>(GetCurrentThreadId());
}

static inline int setpriority(int, int, int nice_val) {
  // Elevate the USB stream thread (nice <= -15) to TIME_CRITICAL + Windows MMCSS "Pro Audio"
  // so the kernel scheduler prioritizes bulk-IN reap/submit over background desktop work.
  // Keep DSP/decode threads at NORMAL (prio 13 in HIGH_PRIORITY_CLASS), while main.cpp elevates
  // libusb's windows_iocp_thread to TIME_CRITICAL (prio 15) and lowers the GUI thread to BELOW_NORMAL (12).
  if (nice_val <= -15) {
    fpv::boost_thread_mmcss_pro_audio();
    return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) ? 0 : -1;
  }
  return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL) ? 0 : -1;
}
#endif
