#include "rpc_dispatcher.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>
#include <WiFi.h>

#include "app_state.h"
#include "config.h"
#include "net_manager.h"
#include "ws_server.h"

namespace {

// ---------- Async scan state ----------
//
// scanNetworks is the only RPC method whose response is not emitted
// synchronously from handleMessage(). startScan() kicks off an async
// ESP-IDF scan and stashes the originating client id + rpc id here;
// processScanResults() polls WiFi.scanComplete() from the main loop
// and, once the scan finishes, looks the client back up via WsServer
// to emit the deferred response.

bool     scanInProgress = false;
uint32_t scanClientId   = 0;
int      scanRpcId      = 0;

// ---------- JSON-RPC response helpers ----------

void sendResult(AsyncWebSocketClient* client, int id, const JsonDocument& result) {
  JsonDocument response;
  response["jsonrpc"] = "2.0";
  response["result"]  = result;
  response["id"]      = id;

  String body;
  serializeJson(response, body);
  client->text(body);
}

void sendError(AsyncWebSocketClient* client, int id, int code, const char* message) {
  JsonDocument response;
  response["jsonrpc"]          = "2.0";
  response["error"]["code"]    = code;
  response["error"]["message"] = message;
  response["id"]               = id;

  String body;
  serializeJson(response, body);
  client->text(body);
}

// Map ESP-IDF wifi_auth_mode_t to a stable lowercase string the Flutter
// NetworkInfo model can decode into its `encryptType` field.
const char* encryptTypeToString(wifi_auth_mode_t type) {
  switch (type) {
    case WIFI_AUTH_OPEN:            return "open";
    case WIFI_AUTH_WEP:             return "wep";
    case WIFI_AUTH_WPA_PSK:         return "wpa";
    case WIFI_AUTH_WPA2_PSK:        return "wpa2";
    case WIFI_AUTH_WPA_WPA2_PSK:    return "wpa_wpa2";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "wpa2_enterprise";
    case WIFI_AUTH_WPA3_PSK:        return "wpa3";
    case WIFI_AUTH_WPA2_WPA3_PSK:   return "wpa2_wpa3";
    case WIFI_AUTH_WAPI_PSK:        return "wapi";
    default:                        return "unknown";
  }
}

// ---------- Method implementations ----------

JsonDocument methodGetStatus(const JsonDocument& /*params*/) {
  JsonDocument result;
  result["mode"]   = AppState::currentMode;
  result["ip"]     = AppState::currentIP;
  result["device"] = AppState::deviceName;

  if (AppState::currentMode == "STA") {
    result["ssid"] = WiFi.SSID();
    result["rssi"] = WiFi.RSSI();
  }
  return result;
}

JsonDocument methodSetWifi(const JsonDocument& params) {
  JsonDocument result;

  const char* ssid     = params["ssid"];
  const char* password = params["password"];

  if (!ssid || strlen(ssid) == 0) {
    result["error"] = "SSID required";
    return result;
  }

  NetManager::saveCredentials(ssid, password);
  Serial.printf("[Config] Saved SSID: %s\n", ssid);

  result["status"]  = "saved";
  result["message"] = "Rebooting...";
  return result;
}

// ---------- scanNetworks (async) ----------

void startScan(AsyncWebSocketClient* client, int id) {
  if (scanInProgress) {
    sendError(client, id, -32000, "Scan already in progress");
    return;
  }

  Serial.println("[Scan] Starting async WiFi scan...");

  // Passive + show_hidden=false is the only combination that cooperates
  // with an active softAP serving a connected client. Active scans
  // channel-hop and probe-request transmission both abort the scan with
  // WIFI_SCAN_FAILED (-2) while softAP is busy on its fixed channel.
  // Trade-offs:
  //   * ~4 s total (300 ms/channel) instead of ~1.5 s active.
  //   * Hidden APs won't appear in results — the Dart NetworkInfo model
  //     defaults `hidden` to false, which is fine.
  // See memory:project_async_websocket_quirks.
  const int ret = WiFi.scanNetworks(
      /*async=*/       true,
      /*show_hidden=*/ false,
      /*passive=*/     true,
      /*max_ms_per_chan=*/Config::SCAN_MAX_MS_PER_CHANNEL);
  if (ret == WIFI_SCAN_FAILED) {
    Serial.println("[Scan] Failed to start scan");
    sendError(client, id, -32000, "Failed to start WiFi scan");
    return;
  }

  scanInProgress = true;
  scanClientId   = client->id();
  scanRpcId      = id;
}

void processScanResults() {
  if (!scanInProgress) return;

  const int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) return; // still running, retry next loop

  // Scan finished — either results are ready (n >= 0) or it failed (n < 0).
  AsyncWebSocketClient* client = WsServer::client(scanClientId);

  if (n < 0) {
    Serial.printf("[Scan] Scan failed (code %d)\n", n);
    if (client && client->status() == WS_CONNECTED) {
      sendError(client, scanRpcId, -32000, "WiFi scan failed");
    }
  } else {
    Serial.printf("[Scan] Found %d networks\n", n);

    JsonDocument result;
    JsonArray networks = result["networks"].to<JsonArray>();

    // Snapshot the currently-connected BSSID (if any) so we can flag the
    // matching scan entry with `current = true`. In AP-only mode this
    // stays empty and no entry is marked.
    const bool   staConnected = (WiFi.status() == WL_CONNECTED);
    const String currentBssid = staConnected ? WiFi.BSSIDstr() : String();

    for (int i = 0; i < n; i++) {
      JsonObject net = networks.add<JsonObject>();
      const String ssid  = WiFi.SSID(i);
      const String bssid = WiFi.BSSIDstr(i);
      net["ssid"]        = ssid;
      net["encryptType"] = encryptTypeToString(WiFi.encryptionType(i));
      net["rssi"]        = WiFi.RSSI(i);
      net["bssid"]       = bssid;
      net["channel"]     = WiFi.channel(i);
      net["hidden"]      = (ssid.length() == 0);
      net["current"]     = staConnected && bssid.equalsIgnoreCase(currentBssid);
    }
    result["count"] = n;

    if (client && client->status() == WS_CONNECTED) {
      sendResult(client, scanRpcId, result);
    } else {
      Serial.println("[Scan] Client disconnected before scan completed; dropping result");
    }
  }

  WiFi.scanDelete();
  scanInProgress = false;
  scanClientId   = 0;
  scanRpcId      = 0;
}

} // namespace

namespace Rpc {

void handleMessage(AsyncWebSocketClient* client, uint8_t* data, size_t len) {
  // Length-aware parse. Don't rely on the lib's save/restore of data[len]
  // — it works in this fork but is not portable across ESPAsyncWebServer
  // forks. Passing len to deserializeJson guarantees we never read past
  // the frame.
  Serial.printf("[WS] Recv #%u (%u bytes): %.*s\n",
                client->id(),
                static_cast<unsigned>(len),
                static_cast<int>(len),
                reinterpret_cast<const char*>(data));

  JsonDocument request;
  const DeserializationError err = deserializeJson(request, data, len);

  if (err) {
    Serial.printf("[RPC] Parse error: %s\n", err.c_str());
    sendError(client, 0, -32700, "Parse error: invalid JSON");
    return;
  }

  const char* jsonrpc = request["jsonrpc"];
  if (!jsonrpc || strcmp(jsonrpc, "2.0") != 0) {
    sendError(client, 0, -32600, "Invalid request: missing jsonrpc 2.0");
    return;
  }

  const char* method = request["method"];
  if (!method) {
    sendError(client, 0, -32600, "Invalid request: missing method");
    return;
  }

  const int id = request["id"] | 0;
  const JsonDocument params = request["params"];

  Serial.printf("[RPC] Method: %s (id: %d, client: #%u)\n",
                method, id, client->id());

  if (strcmp(method, "getStatus") == 0) {
    sendResult(client, id, methodGetStatus(params));
  }
  else if (strcmp(method, "setWifi") == 0) {
    JsonDocument result = methodSetWifi(params);
    sendResult(client, id, result);
    // Deferred reboot: let the response frame flush, then let main loop
    // tear down.
    if (result["status"].is<const char*>() &&
        strcmp(result["status"], "saved") == 0) {
      AppState::pendingReboot     = true;
      AppState::rebootRequestTime = millis();
    }
  }
  else if (strcmp(method, "scanNetworks") == 0) {
    // Async: response emitted from Rpc::loop() once the scan completes.
    startScan(client, id);
  }
  else {
    sendError(client, id, -32601, "Method not found");
  }
}

void loop() {
  processScanResults();
}

} // namespace Rpc
