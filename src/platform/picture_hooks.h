// SPDX-License-Identifier: GPL-2.0-only
// Runtime hooks allowing fpv-display to configure smooth_lines (ELA deinterlacer) and USB adapter selection
// without modifying the upstream kepyur submodule.
#pragma once

#include <cstdint>
#include <string>

bool fpv_smooth_lines_enabled();
void fpv_set_smooth_lines(bool on);

void fpv_set_target_usb(uint16_t rtl_pid, int bus, const std::string &port);
uint16_t fpv_target_usb_pid();
int fpv_target_usb_bus();
std::string fpv_target_usb_port();
