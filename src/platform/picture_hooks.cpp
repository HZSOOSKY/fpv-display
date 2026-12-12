// SPDX-License-Identifier: GPL-2.0-only
#include "picture_hooks.h"

#include <atomic>

namespace {
std::atomic<bool> g_smooth_lines{true};
}  // namespace

bool fpv_smooth_lines_enabled() { return g_smooth_lines.load(std::memory_order_relaxed); }

void fpv_set_smooth_lines(bool on) { g_smooth_lines.store(on, std::memory_order_relaxed); }
