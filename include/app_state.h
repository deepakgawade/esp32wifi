#pragma once

#include <Arduino.h>

// Shared runtime state that crosses module boundaries.
// Definitions live in app_state.cpp. Keep this list short — most state
// should be private to its owning module's anonymous namespace.
namespace AppState {

// Human-readable device id derived from chip MAC (e.g. "iotnode_ab12").
// Set once at boot, read by mDNS and the getStatus RPC.
extern String deviceName;

// Current radio role: "AP" or "STA". Written by NetManager, read everywhere.
extern String currentMode;

// Current routable IP (softAPIP in AP mode, localIP in STA mode).
extern String currentIP;

// Deferred reboot state. Set by the setWifi RPC handler, consumed by main loop.
extern bool          pendingReboot;
extern unsigned long rebootRequestTime;

} // namespace AppState
