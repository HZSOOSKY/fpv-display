// SPDX-License-Identifier: GPL-2.0-only
// macOS compatibility shim for kepyur's Linux-oriented thread priority call in radio.cpp.
#pragma once
#ifdef __APPLE__
#include <cstdint>
#include <pthread.h>
#include <pthread/qos.h>

static inline int gettid() {
  // Elevate the calling USB/DSP thread to User-Interactive QoS on macOS.
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  uint64_t tid = 0;
  pthread_threadid_np(nullptr, &tid);
  return static_cast<int>(tid & 0x7fffffffU);
}
#endif
