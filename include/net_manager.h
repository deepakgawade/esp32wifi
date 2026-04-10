#pragma once

// WiFi + mDNS lifecycle manager.
//
// Responsibilities:
//   * Bring the radio up in either STA (from saved creds) or AP (fallback).
//   * Keep the device in WIFI_AP_STA permanently while in AP mode — see
//     memory:project_async_websocket_quirks — so scans never have to flip
//     WiFi.mode() underneath a connected client.
//   * Drive reconnect logic and the status LED from the main loop.
//   * Persist new WiFi credentials into NVS.
namespace NetManager {

// Read saved credentials, try STA, fall back to AP. Starts mDNS on STA.
// Must run after AppState::deviceName is populated.
void begin();

// Periodic pump: reconnect in STA mode, blink LED in AP mode.
void loop();

// Persist new WiFi credentials to NVS. Caller is responsible for
// rebooting the device (setWifi RPC does this).
void saveCredentials(const char* ssid, const char* password);

} // namespace NetManager
