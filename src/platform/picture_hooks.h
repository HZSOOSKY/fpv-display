// SPDX-License-Identifier: GPL-2.0-only
// Runtime hooks allowing fpv-display to configure smooth_lines (ELA deinterlacer), USB adapter selection,
// and RTL8822BU USB 3 C2H RX-DMA unwedge recovery without modifying upstream submodules.
#pragma once

#include <cstdint>
#include <string>

bool fpv_smooth_lines_enabled();
void fpv_set_smooth_lines(bool on);

void fpv_set_target_usb(uint16_t rtl_pid, int bus, const std::string &port);
uint16_t fpv_target_usb_pid();
int fpv_target_usb_bus();
std::string fpv_target_usb_port();

int fpv_usb_depth();
void fpv_set_usb_depth(int depth);

unsigned fpv_usb_pkt_timeout_ms();
void fpv_set_usb_pkt_timeout_ms(unsigned ms);

bool fpv_allow_rate_fallback();
void fpv_set_allow_rate_fallback(bool allow);

// On-chip C2H RX-DMA unwedge wait (microseconds):
//   -1 (default, auto): 0 until a C2H wedge is detected on this host, then 100 us on USB 3
//    0                : disabled (wait forever in SEND, as upstream)
//   >0 (50..5000)     : armed from the very first bank on USB 3
// Environment variable WSDR_WEDGE_US overrides this when set.
int fpv_usb_unwedge_us();
void fpv_set_usb_unwedge_us(int us);

// Effective unwedge_us to seed into stream8822b.S for a run on the given link speed.
unsigned fpv_effective_unwedge_us(bool superspeed);

// Process-wide C2H wedge memory and pulse telemetry.
void fpv_note_c2h_wedge();
bool fpv_c2h_wedge_seen();
void fpv_note_unwedge_pulse(uint64_t count = 1);
uint64_t fpv_unwedge_pulse_count();

// Per-decode-thread bad-sample prefix (samples at start of the next FrontEnd::decode() block
// originating from a concealed USB bank drop or post-drop FIR seam) for pixel-domain temporal row hold.
void fpv_set_decode_bad_prefix(uint32_t samples);
uint32_t fpv_take_decode_bad_prefix();
void fpv_note_concealed_rows(uint64_t count = 1);
uint64_t fpv_concealed_row_count();
bool fpv_conceal_disabled();
