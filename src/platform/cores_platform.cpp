// SPDX-License-Identifier: GPL-2.0-only
// Platform-neutral implementation of kepyur's CPU affinity helpers for macOS and non-Linux hosts.
// On Apple Silicon / macOS, thread scheduling is handled via QoS classes rather than CPU masks.
#include "cores.h"

namespace kp {

int fastest_core(bool *alone) {
  if (alone) *alone = false;
  return -1;
}

bool keep_on_core(int) { return false; }

void any_core() {}

}  // namespace kp
