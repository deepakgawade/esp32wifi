#pragma once

#include <stdint.h>

// Central place for every tunable in the firmware. Prefer adding new
// numeric/string constants here rather than scattering them across modules.
namespace Config {

// ---------- Access Point (provisioning) ----------
constexpr const char* AP_SSID     = "IOTNODE_SETUP";
constexpr const char* AP_PASSWORD = "12345678";

// ---------- Station mode ----------
constexpr unsigned long STA_CONNECT_TIMEOUT_MS    = 10000;
constexpr unsigned long STA_RECONNECT_INTERVAL_MS = 30000;

// ---------- WebSocket server ----------
constexpr uint16_t WS_PORT = 81;
// Server-initiated ping interval. The lib sends a ping when no frames have
// been exchanged for this many seconds, keeping NAT state alive and
// surfacing dead links via the internal ack timeout.
constexpr uint16_t WS_KEEPALIVE_SECONDS = 20;

// ---------- WiFi scan (see project_async_websocket_quirks memory) ----------
// Passive scan dwell time per channel. Passive+show_hidden=false is the only
// combination that cooperates with an active softAP serving a connected client.
constexpr uint16_t SCAN_MAX_MS_PER_CHANNEL = 300;

// ---------- Hardware ----------
constexpr int           LED_PIN                 = 2;
constexpr unsigned long LED_BLINK_INTERVAL_MS   = 500;

// ---------- System ----------
// Delay between an RPC requesting a reboot and the actual ESP.restart()
// so the response frame has time to flush over the socket.
constexpr unsigned long REBOOT_DELAY_MS = 500;

// NVS namespace for persisted WiFi credentials.
constexpr const char* NVS_WIFI_NAMESPACE = "wifi";

} // namespace Config
