// SPDX-License-Identifier: GPL-2.0-only
// Windows real-time streaming helpers:
//  1. MMCSS "Pro Audio" registration (avrt.dll) for low-latency USB/IOCP threads.
//  2. RAII High-Performance power scheme activation (powrprof.dll) to disable PCIe ASPM L0s/L1
//     and prevent CPU/Infinity Fabric clock throttling while streaming 40 MS/s over USB 3,
//     automatically restoring the user's previous power scheme on normal exit or Ctrl+C.
#pragma once
#ifdef _WIN32

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>

namespace fpv {

inline bool boost_thread_mmcss_pro_audio() {
  using AvSetFn = HANDLE(WINAPI *)(LPCWSTR, LPDWORD);
  using AvPrioFn = BOOL(WINAPI *)(HANDLE, INT);
  static HMODULE avrt = LoadLibraryW(L"avrt.dll");
  if (!avrt) return false;
  static auto set_fn = reinterpret_cast<AvSetFn>(reinterpret_cast<void *>(GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW")));
  static auto prio_fn = reinterpret_cast<AvPrioFn>(reinterpret_cast<void *>(GetProcAddress(avrt, "AvSetMmThreadPriority")));
  if (!set_fn) return false;
  DWORD task_idx = 0;
  HANDLE h = set_fn(L"Pro Audio", &task_idx);
  if (!h) return false;
  if (prio_fn) prio_fn(h, 2 /* AVRT_PRIORITY_CRITICAL */);
  return true;
}

class WinPowerBoostGuard {
 public:
  WinPowerBoostGuard() {
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    exec_state_set_ = true;

    if (std::getenv("FPV_NO_POWER_BOOST") != nullptr) return;

    HMODULE powr = LoadLibraryW(L"powrprof.dll");
    if (!powr) return;
    auto get_fn = reinterpret_cast<GetSchemeFn>(reinterpret_cast<void *>(GetProcAddress(powr, "PowerGetActiveScheme")));
    auto set_fn = reinterpret_cast<SetSchemeFn>(reinterpret_cast<void *>(GetProcAddress(powr, "PowerSetActiveScheme")));
    if (!get_fn || !set_fn) return;

    GUID *cur = nullptr;
    if (get_fn(nullptr, &cur) != ERROR_SUCCESS || !cur) return;
    const GUID orig = *cur;
    LocalFree(cur);

    // Built-in Windows High Performance scheme (GUID_MIN_POWER_SAVINGS):
    // disables PCIe ASPM L0s/L1 and locks CPU minimum state so AMD/Intel xHCI bulk-IN stays stutter-free.
    static constexpr GUID kHighPerf = {
        0x8c5e7fda, 0xe8bf, 0x4a96, {0x9a, 0x85, 0xa6, 0xe2, 0x3a, 0x8c, 0x63, 0x5c}};
    if (IsEqualGUID(orig, kHighPerf)) return;

    if (set_fn(nullptr, &kHighPerf) == ERROR_SUCCESS) {
      g_set_fn() = set_fn;
      g_orig_guid() = orig;
      g_need_restore().store(true, std::memory_order_release);
      std::atexit(&restore_global);
      SetConsoleCtrlHandler(&ctrl_handler, TRUE);
      std::fprintf(stderr, "stream: activated Windows High Performance power plan (will restore on exit)\n");
    }
  }

  ~WinPowerBoostGuard() {
    restore_global();
    if (exec_state_set_) {
      SetThreadExecutionState(ES_CONTINUOUS);
    }
  }

  WinPowerBoostGuard(const WinPowerBoostGuard &) = delete;
  WinPowerBoostGuard &operator=(const WinPowerBoostGuard &) = delete;

 private:
  using GetSchemeFn = DWORD(WINAPI *)(HKEY, GUID **);
  using SetSchemeFn = DWORD(WINAPI *)(HKEY, const GUID *);

  static SetSchemeFn &g_set_fn() {
    static SetSchemeFn fn = nullptr;
    return fn;
  }
  static GUID &g_orig_guid() {
    static GUID g{};
    return g;
  }
  static std::atomic<bool> &g_need_restore() {
    static std::atomic<bool> flag{false};
    return flag;
  }

  static void restore_global() {
    if (g_need_restore().exchange(false, std::memory_order_acq_rel)) {
      if (auto fn = g_set_fn()) {
        const GUID orig = g_orig_guid();
        fn(nullptr, &orig);
      }
    }
  }

  static BOOL WINAPI ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT || ctrl_type == CTRL_BREAK_EVENT || ctrl_type == CTRL_CLOSE_EVENT ||
        ctrl_type == CTRL_LOGOFF_EVENT || ctrl_type == CTRL_SHUTDOWN_EVENT) {
      restore_global();
    }
    return FALSE;
  }

  bool exec_state_set_ = false;
};

}  // namespace fpv
#endif
