#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <ESPAsyncWebServer.h>

// ---------- Configuration ----------

static const char* AP_SSID     = "IOTNODE_SETUP";
static const char* AP_PASSWORD = "12345678";
static const unsigned long STA_TIMEOUT_MS = 10000;
static const int LED_PIN = 2;
static const int WS_PORT = 81;
// Server-initiated WS ping interval. The lib sends a ping when no
// frames have been exchanged for this many seconds, which keeps NAT
// state alive and surfaces dead links via _onTimeout().
static const uint16_t WS_KEEPALIVE_SECONDS = 20;

// ---------- Globals ----------

AsyncWebServer server(WS_PORT);
AsyncWebSocket wsEndpoint("/");
Preferences prefs;
String deviceName;
String currentMode; // "AP" or "STA"
String currentIP;
bool pendingReboot = false;
unsigned long rebootRequestTime = 0;

// LED blink state (non-blocking)
static unsigned long ledLastToggle = 0;
static bool ledState = false;

// Auto-reconnect state
static unsigned long lastReconnectAttempt = 0;
static const unsigned long RECONNECT_INTERVAL_MS = 30000;

// Async WiFi scan state (scan is deferred — response sent from loop())
static bool scanInProgress = false;
static uint32_t scanClientId = 0;
static int scanRpcId = 0;

// ---------- Forward Declarations ----------

void setupWiFi();
bool startSTA(const String& ssid, const String& password);
void startAP();
void setupMDNS();
void setupWebSocket();
void onWsEvent(AsyncWebSocket* server, AsyncWebSocketClient* client,
               AwsEventType type, void* arg, uint8_t* data, size_t len);
void handleRpcMessage(AsyncWebSocketClient* client, uint8_t* data, size_t len);
void blinkLED();
String getChipIdHex();

// JSON-RPC method handlers
JsonDocument rpcGetStatus(const JsonDocument& params);
JsonDocument rpcSetWifi(const JsonDocument& params);
void startScan(AsyncWebSocketClient* client, int id);
void processScanResults();
const char* encryptTypeToString(wifi_auth_mode_t type);

// JSON-RPC response helpers
void sendRpcResult(AsyncWebSocketClient* client, int id, const JsonDocument& result);
void sendRpcError(AsyncWebSocketClient* client, int id, int code, const char* message);

// ---------- Setup & Loop ----------

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\n========== IoT Node Booting ==========");

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  deviceName = "iotnode_" + getChipIdHex();
  Serial.printf("Device name: %s\n", deviceName.c_str());

  setupWiFi();
  setupWebSocket();

  Serial.println("========== Boot Complete ==========\n");
}

void loop() {
  // Deferred reboot after setWifi
  if (pendingReboot && (millis() - rebootRequestTime > 500)) {
    Serial.println("[System] Rebooting...");
    ESP.restart();
  }

  if (currentMode == "AP") {
    blinkLED();
  }

  // Auto-reconnect in STA mode
  if (currentMode == "STA" && WiFi.status() != WL_CONNECTED) {
    digitalWrite(LED_PIN, LOW);
    unsigned long now = millis();
    if (now - lastReconnectAttempt > RECONNECT_INTERVAL_MS) {
      lastReconnectAttempt = now;
      Serial.println("[WiFi] Connection lost. Attempting reconnect...");
      WiFi.reconnect();
    }
  } else if (currentMode == "STA" && WiFi.status() == WL_CONNECTED) {
    digitalWrite(LED_PIN, HIGH);
  }

  // Poll for async WiFi scan completion and send deferred RPC response
  processScanResults();

  // Clean up disconnected WebSocket clients periodically
  wsEndpoint.cleanupClients();
}

// ---------- WiFi Setup ----------

void setupWiFi() {
  WiFi.mode(WIFI_AP_STA);

  prefs.begin("wifi", true);
  String savedSSID = prefs.getString("ssid", "");
  String savedPass = prefs.getString("password", "");
  prefs.end();

  bool connected = false;

  if (savedSSID.length() > 0) {
    Serial.printf("[WiFi] Saved credentials found for: %s\n", savedSSID.c_str());
    connected = startSTA(savedSSID, savedPass);
  } else {
    Serial.println("[WiFi] No saved credentials.");
  }

  if (connected) {
    currentMode = "STA";
    currentIP = WiFi.localIP().toString();
    Serial.printf("[WiFi] Connected! IP: %s\n", currentIP.c_str());
    digitalWrite(LED_PIN, HIGH);
    setupMDNS();
  } else {
    currentMode = "AP";
    startAP();
  }
}

// ---------- Station Mode ----------

bool startSTA(const String& ssid, const String& password) {
  Serial.printf("[STA] Connecting to WiFi: %s\n", ssid.c_str());

  WiFi.begin(ssid.c_str(), password.c_str());

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < STA_TIMEOUT_MS) {
    delay(250);
    Serial.print(".");
  }
  Serial.println();

  return WiFi.status() == WL_CONNECTED;
}

// ---------- Access Point Mode ----------

void startAP() {
  Serial.println("[AP] Starting Access Point...");
  Serial.printf("[AP] SSID: %s  Password: %s\n", AP_SSID, AP_PASSWORD);

  // Stay in AP_STA mode so scanNetworks() doesn't need to flip the
  // radio mode at runtime. Flipping WiFi.mode() while a client is
  // connected via the AP tears down the AP interface briefly and
  // closes any open TCP/WS connections — that was the previous
  // mysterious "websocket closed" cause when scanNetworks was called
  // by an AP-connected provisioner. Keeping STA enabled-but-idle here
  // is harmless because there are no saved credentials to roam to.
  WiFi.mode(WIFI_AP_STA);

  // Configure static IP before starting softAP
  IPAddress apIP(192, 168, 4, 1);
  IPAddress gateway(192, 168, 4, 1);
  IPAddress subnet(255, 255, 255, 0);
  WiFi.softAPConfig(apIP, gateway, subnet);

  WiFi.softAP(AP_SSID, AP_PASSWORD);
  delay(100); // Let AP interface fully initialize

  currentIP = WiFi.softAPIP().toString();
  Serial.printf("[AP] AP started. IP: %s\n", currentIP.c_str());
}

// ---------- mDNS (Station Mode Only) ----------

void setupMDNS() {
  if (!MDNS.begin(deviceName.c_str())) {
    Serial.println("[mDNS] ERROR: Failed to start mDNS!");
    return;
  }

  MDNS.addService("ws", "tcp", WS_PORT);

  Serial.printf("[mDNS] Started: %s.local\n", deviceName.c_str());
  Serial.printf("[mDNS] Service: _ws._tcp on port %d\n", WS_PORT);
}

// ---------- WebSocket Server (Async) ----------

void setupWebSocket() {
  wsEndpoint.onEvent(onWsEvent);
  server.addHandler(&wsEndpoint);
  server.begin();
  Serial.printf("[WS] AsyncWebSocket server started on port %d\n", WS_PORT);
}

void onWsEvent(AsyncWebSocket* server, AsyncWebSocketClient* client,
               AwsEventType type, void* arg, uint8_t* data, size_t len) {
  switch (type) {
    case WS_EVT_CONNECT:
      // Enable server-side keep-alive pings on this client. Without this
      // the lib never pings, and idle TCP sockets get reaped by NAT/routers
      // (or by AsyncTCP's ack timeout on the next write), looking like a
      // mysterious "websocket closed".
      client->keepAlivePeriod(WS_KEEPALIVE_SECONDS);
      Serial.printf("[WS] Client #%u connected from %s (heap=%u)\n",
                    client->id(), client->remoteIP().toString().c_str(),
                    (unsigned)ESP.getFreeHeap());
      break;

    case WS_EVT_DISCONNECT:
      // The lib does not pass close code/reason into WS_EVT_DISCONNECT;
      // it fires WS_EVT_ERROR first when the peer sends a close frame
      // with reasonCode > 1001. So if you saw an [WS][ERR] line just
      // before this, that's your reason.
      Serial.printf("[WS] Client #%u disconnected (heap=%u, clients=%u)\n",
                    client->id(), (unsigned)ESP.getFreeHeap(),
                    (unsigned)wsEndpoint.count());
      break;

    case WS_EVT_DATA: {
      AwsFrameInfo* info = (AwsFrameInfo*)arg;
      // Single-frame, unfragmented text frames only. JSON-RPC requests
      // here are tiny so this is fine. If you ever need >1KB requests
      // you'll have to reassemble fragments across calls.
      if (info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT) {
        handleRpcMessage(client, data, len);
      } else {
        Serial.printf("[WS] Client #%u dropped frame (final=%u idx=%llu len=%llu opcode=%u chunk=%u)\n",
                      client->id(), info->final,
                      (unsigned long long)info->index,
                      (unsigned long long)info->len,
                      info->opcode, (unsigned)len);
      }
      break;
    }

    case WS_EVT_ERROR: {
      // arg points to a uint16_t reasonCode, data is the (non-null-terminated)
      // reason string from the peer's close frame.
      uint16_t reasonCode = arg ? *(uint16_t*)arg : 0;
      String reason;
      if (data && len > 0) reason = String((const char*)data).substring(0, len);
      Serial.printf("[WS][ERR] Client #%u code=%u reason=\"%s\"\n",
                    client->id(), reasonCode, reason.c_str());
      break;
    }

    case WS_EVT_PONG:
      // Useful when chasing a "did the link die" question.
      Serial.printf("[WS] Client #%u pong (%u bytes)\n", client->id(), (unsigned)len);
      break;
  }
}

// ---------- JSON-RPC Dispatcher ----------

void handleRpcMessage(AsyncWebSocketClient* client, uint8_t* data, size_t len) {
  // Length-aware parse: don't rely on the lib's save/restore of data[len]
  // (it works in this fork but is not portable across ESPAsyncWebServer
  // forks). Pass len to deserializeJson so it never reads past the frame.
  Serial.printf("[WS] Recv #%u (%u bytes): %.*s\n",
                client->id(), (unsigned)len, (int)len, (const char*)data);

  JsonDocument request;
  DeserializationError err = deserializeJson(request, data, len);

  if (err) {
    Serial.printf("[RPC] Parse error: %s\n", err.c_str());
    sendRpcError(client, 0, -32700, "Parse error: invalid JSON");
    return;
  }

  const char* jsonrpc = request["jsonrpc"];
  if (!jsonrpc || strcmp(jsonrpc, "2.0") != 0) {
    sendRpcError(client, 0, -32600, "Invalid request: missing jsonrpc 2.0");
    return;
  }

  const char* method = request["method"];
  if (!method) {
    sendRpcError(client, 0, -32600, "Invalid request: missing method");
    return;
  }

  int id = request["id"] | 0;
  JsonDocument params = request["params"];

  Serial.printf("[RPC] Method: %s (id: %d, client: #%u)\n", method, id, client->id());

  if (strcmp(method, "getStatus") == 0) {
    JsonDocument result = rpcGetStatus(params);
    sendRpcResult(client, id, result);
  }
  else if (strcmp(method, "setWifi") == 0) {
    JsonDocument result = rpcSetWifi(params);
    sendRpcResult(client, id, result);
    if (result["status"].is<const char*>() && strcmp(result["status"], "saved") == 0) {
      pendingReboot = true;
      rebootRequestTime = millis();
    }
  }
  else if (strcmp(method, "scanNetworks") == 0) {
    // Start async scan — response is sent later from processScanResults()
    startScan(client, id);
  }
  else {
    sendRpcError(client, id, -32601, "Method not found");
  }
}

// ---------- JSON-RPC Method Implementations ----------

JsonDocument rpcGetStatus(const JsonDocument& params) {
  JsonDocument result;
  result["mode"] = currentMode;
  result["ip"] = currentIP;
  result["device"] = deviceName;

  if (currentMode == "STA") {
    result["ssid"] = WiFi.SSID();
    result["rssi"] = WiFi.RSSI();
  }

  return result;
}

JsonDocument rpcSetWifi(const JsonDocument& params) {
  JsonDocument result;

  const char* ssid = params["ssid"];
  const char* password = params["password"];

  if (!ssid || strlen(ssid) == 0) {
    result["error"] = "SSID required";
    return result;
  }

  prefs.begin("wifi", false);
  prefs.putString("ssid", ssid);
  prefs.putString("password", password ? password : "");
  prefs.end();

  Serial.printf("[Config] Saved SSID: %s\n", ssid);

  result["status"] = "saved";
  result["message"] = "Rebooting...";
  return result;
}

void startScan(AsyncWebSocketClient* client, int id) {
  if (scanInProgress) {
    sendRpcError(client, id, -32000, "Scan already in progress");
    return;
  }

  Serial.println("[Scan] Starting async WiFi scan...");

  // No mode flipping here — startAP() already left us in WIFI_AP_STA.
  // Use a *passive* scan: it only listens for beacons instead of
  // transmitting probe requests. Active scans channel-hop the radio
  // and the ESP-IDF driver aborts them with WIFI_SCAN_FAILED (-2)
  // when softAP is busy serving a connected client on a fixed channel
  // — that was the "WiFi scan failed" error on AP-mode provisioning.
  // Passive scans cooperate with an active softAP at the cost of
  // taking ~300ms per channel, so the call returns slower (~4s).
  // show_hidden MUST stay false here. Setting it to true makes ESP-IDF
  // transmit probe requests even on a "passive" scan (probes are the
  // only way to discover APs that don't put their SSID in beacons), and
  // probe-request transmission while softAP is serving a connected
  // client aborts the scan with WIFI_SCAN_FAILED (-2) — same root cause
  // as the active-scan bug. Trade-off: hidden APs do not appear in the
  // result list, so the `hidden` field on each network will always be
  // false. The Dart NetworkInfo model defaults to false, which is fine.
  int ret = WiFi.scanNetworks(
      /*async=*/true,
      /*show_hidden=*/false,
      /*passive=*/true,
      /*max_ms_per_chan=*/300);
  if (ret == WIFI_SCAN_FAILED) {
    Serial.println("[Scan] Failed to start scan");
    sendRpcError(client, id, -32000, "Failed to start WiFi scan");
    return;
  }

  scanInProgress = true;
  scanClientId = client->id();
  scanRpcId = id;
}

void processScanResults() {
  if (!scanInProgress) return;

  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) return; // still running, check again next loop

  // Scan finished — either results are ready (n >= 0) or it failed (n < 0)
  AsyncWebSocketClient* client = wsEndpoint.client(scanClientId);

  if (n < 0) {
    Serial.printf("[Scan] Scan failed (code %d)\n", n);
    if (client && client->status() == WS_CONNECTED) {
      sendRpcError(client, scanRpcId, -32000, "WiFi scan failed");
    }
  } else {
    Serial.printf("[Scan] Found %d networks\n", n);

    JsonDocument result;
    JsonArray networks = result["networks"].to<JsonArray>();

    // Snapshot the currently-connected BSSID (if any) so we can flag the
    // matching scan entry with `current = true`. In AP-only mode this
    // stays empty and no entry is marked.
    bool staConnected = (WiFi.status() == WL_CONNECTED);
    String currentBssid = staConnected ? WiFi.BSSIDstr() : String();

    for (int i = 0; i < n; i++) {
      JsonObject net = networks.add<JsonObject>();
      String ssid = WiFi.SSID(i);
      String bssid = WiFi.BSSIDstr(i);
      net["ssid"] = ssid;
      net["encryptType"] = encryptTypeToString(WiFi.encryptionType(i));
      net["rssi"] = WiFi.RSSI(i);
      net["bssid"] = bssid;
      net["channel"] = WiFi.channel(i);
      net["hidden"] = (ssid.length() == 0);
      net["current"] = staConnected && bssid.equalsIgnoreCase(currentBssid);
    }
    result["count"] = n;

    if (client && client->status() == WS_CONNECTED) {
      sendRpcResult(client, scanRpcId, result);
    } else {
      Serial.println("[Scan] Client disconnected before scan completed; dropping result");
    }
  }

  WiFi.scanDelete();

  // No mode restore — we stay in AP_STA permanently in AP mode now.
  // See startAP() for the rationale.

  scanInProgress = false;
  scanClientId = 0;
  scanRpcId = 0;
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

// ---------- JSON-RPC Response Helpers ----------

void sendRpcResult(AsyncWebSocketClient* client, int id, const JsonDocument& result) {
  JsonDocument response;
  response["jsonrpc"] = "2.0";
  response["result"] = result;
  response["id"] = id;

  String body;
  serializeJson(response, body);
  client->text(body);
}

void sendRpcError(AsyncWebSocketClient* client, int id, int code, const char* message) {
  JsonDocument response;
  response["jsonrpc"] = "2.0";
  response["error"]["code"] = code;
  response["error"]["message"] = message;
  response["id"] = id;

  String body;
  serializeJson(response, body);
  client->text(body);
}

// ---------- Utilities ----------

void blinkLED() {
  unsigned long now = millis();
  if (now - ledLastToggle >= 500) {
    ledLastToggle = now;
    ledState = !ledState;
    digitalWrite(LED_PIN, ledState ? HIGH : LOW);
  }
}

String getChipIdHex() {
  uint64_t mac = ESP.getEfuseMac();
  uint8_t* bytes = (uint8_t*)&mac;
  char id[5];
  snprintf(id, sizeof(id), "%02x%02x", bytes[4], bytes[5]);
  return String(id);
}
