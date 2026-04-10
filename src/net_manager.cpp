#include "net_manager.h"

#include <Arduino.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <WiFi.h>

#include "app_state.h"
#include "config.h"

namespace {

// ---------- File-scope state (not exposed in the header) ----------

Preferences   prefs;
unsigned long lastReconnectAttempt = 0;
unsigned long ledLastToggle        = 0;
bool          ledState             = false;

// ---------- Private helpers ----------

bool startSTA(const String& ssid, const String& password) {
  Serial.printf("[STA] Connecting to WiFi: %s\n", ssid.c_str());

  WiFi.begin(ssid.c_str(), password.c_str());

  const unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED &&
         (millis() - start) < Config::STA_CONNECT_TIMEOUT_MS) {
    delay(250);
    Serial.print(".");
  }
  Serial.println();
  return WiFi.status() == WL_CONNECTED;
}

void startAP() {
  Serial.println("[AP] Starting Access Point...");
  Serial.printf("[AP] SSID: %s  Password: %s\n",
                Config::AP_SSID, Config::AP_PASSWORD);

  // Stay in WIFI_AP_STA permanently while in AP mode. Flipping WiFi.mode()
  // at runtime — e.g. AP -> AP_STA around a scan — tears down the softAP
  // interface briefly and closes any open TCP/WS sockets. See
  // memory:project_async_websocket_quirks.
  WiFi.mode(WIFI_AP_STA);

  const IPAddress apIP(192, 168, 4, 1);
  const IPAddress gateway(192, 168, 4, 1);
  const IPAddress subnet(255, 255, 255, 0);
  WiFi.softAPConfig(apIP, gateway, subnet);

  WiFi.softAP(Config::AP_SSID, Config::AP_PASSWORD);
  delay(100); // Let the AP interface fully initialize.

  AppState::currentIP = WiFi.softAPIP().toString();
  Serial.printf("[AP] AP started. IP: %s\n", AppState::currentIP.c_str());
}

void startMDNS() {
  if (!MDNS.begin(AppState::deviceName.c_str())) {
    Serial.println("[mDNS] ERROR: Failed to start mDNS!");
    return;
  }
  MDNS.addService("ws", "tcp", Config::WS_PORT);
  Serial.printf("[mDNS] Started: %s.local\n", AppState::deviceName.c_str());
  Serial.printf("[mDNS] Service: _ws._tcp on port %d\n", Config::WS_PORT);
}

void blinkLED() {
  const unsigned long now = millis();
  if (now - ledLastToggle >= Config::LED_BLINK_INTERVAL_MS) {
    ledLastToggle = now;
    ledState = !ledState;
    digitalWrite(Config::LED_PIN, ledState ? HIGH : LOW);
  }
}

} // namespace

namespace NetManager {

void begin() {
  WiFi.mode(WIFI_AP_STA);

  prefs.begin(Config::NVS_WIFI_NAMESPACE, /*readOnly=*/true);
  const String savedSSID = prefs.getString("ssid", "");
  const String savedPass = prefs.getString("password", "");
  prefs.end();

  bool connected = false;
  if (savedSSID.length() > 0) {
    Serial.printf("[WiFi] Saved credentials found for: %s\n", savedSSID.c_str());
    connected = startSTA(savedSSID, savedPass);
  } else {
    Serial.println("[WiFi] No saved credentials.");
  }

  if (connected) {
    AppState::currentMode = "STA";
    AppState::currentIP   = WiFi.localIP().toString();
    Serial.printf("[WiFi] Connected! IP: %s\n", AppState::currentIP.c_str());
    digitalWrite(Config::LED_PIN, HIGH);
    startMDNS();
  } else {
    AppState::currentMode = "AP";
    startAP();
  }
}

void loop() {
  if (AppState::currentMode == "AP") {
    blinkLED();
    return;
  }

  // STA mode: drive LED from link state, attempt periodic reconnect.
  if (WiFi.status() != WL_CONNECTED) {
    digitalWrite(Config::LED_PIN, LOW);
    const unsigned long now = millis();
    if (now - lastReconnectAttempt > Config::STA_RECONNECT_INTERVAL_MS) {
      lastReconnectAttempt = now;
      Serial.println("[WiFi] Connection lost. Attempting reconnect...");
      WiFi.reconnect();
    }
  } else {
    digitalWrite(Config::LED_PIN, HIGH);
  }
}

void saveCredentials(const char* ssid, const char* password) {
  prefs.begin(Config::NVS_WIFI_NAMESPACE, /*readOnly=*/false);
  prefs.putString("ssid", ssid);
  prefs.putString("password", password ? password : "");
  prefs.end();
}

} // namespace NetManager
