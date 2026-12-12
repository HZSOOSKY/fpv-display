// SPDX-License-Identifier: GPL-2.0-only
// Windows (MinGW) compatibility shim for kepyur's POSIX thread priority call in radio.cpp.
#pragma once
#ifdef _WIN32
#include <windows.h>

#ifndef PRIO_PROCESS
#define PRIO_PROCESS 0
#endif

static inline int gettid() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  return static_cast<int>(GetCurrentThreadId());
}

static inline int setpriority(int, int, int) { return 0; }
#endif
