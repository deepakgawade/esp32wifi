// IoT Node — AsyncWebSocket + JSON-RPC firmware entry point.
//
// Module layout:
//   config.h          - tunables (pins, timeouts, ports, SSIDs)
//   app_state.h/.cpp  - shared runtime state
//   net_manager.*     - WiFi (AP/STA), mDNS, LED, reconnect
//   ws_server.*       - AsyncWebSocket transport
//   rpc_dispatcher.*  - JSON-RPC methods + async scan
//   util.*            - small helpers (chip id)
//
// main.cpp is kept deliberately thin: boot orchestration and the loop
// tick. Any new logic should land in the appropriate module.

#include <Arduino.h>

#include "app_state.h"
#include "config.h"
#include "net_manager.h"
#include "rpc_dispatcher.h"
#include "util.h"
#include "ws_server.h"

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n========== IoT Node Booting ==========");

  pinMode(Config::LED_PIN, OUTPUT);
  digitalWrite(Config::LED_PIN, LOW);

  AppState::deviceName = "iotnode_" + Util::chipIdHex();
  Serial.printf("Device name: %s\n", AppState::deviceName.c_str());

  NetManager::begin();
  WsServer::begin();

  Serial.println("========== Boot Complete ==========\n");
}

void loop() {
  // Deferred reboot requested by the setWifi RPC: give the response
  // frame time to flush before tearing down.
  if (AppState::pendingReboot &&
      (millis() - AppState::rebootRequestTime > Config::REBOOT_DELAY_MS)) {
    Serial.println("[System] Rebooting...");
    ESP.restart();
  }

  NetManager::loop();  // WiFi reconnect + LED
  Rpc::loop();         // emit deferred RPC responses (async scan)
  WsServer::loop();    // drop stale clients
}
