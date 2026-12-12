// SPDX-License-Identifier: GPL-2.0-only
// Runtime hook allowing fpv-display to toggle PictureOpts::smooth_lines (5-direction ELA deinterlacer)
// without modifying the upstream kepyur submodule.
#pragma once

bool fpv_smooth_lines_enabled();
void fpv_set_smooth_lines(bool on);
