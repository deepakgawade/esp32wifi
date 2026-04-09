# IoT Node — ESP32 WiFi Hotspot Firmware

Production-ready ESP32 firmware that provides dual-mode WiFi (Station + Access Point) with mDNS discovery and a JSON-RPC 2.0 API over WebSocket, designed for use with a Flutter mobile app using `jsonrpc_client` + `WebSocketChannel`.

---

## Architecture Overview

```
+--------------------------+
|       ESP32 Boot         |
+--------------------------+
            |
   Load NVS credentials
            |
     +------+------+
     |             |
  Creds found   No creds
     |             |
  Try STA       Start AP
  (10s timeout)  (fallback)
     |             |
  +--+--+          |
  |     |          |
 OK   Fail         |
  |     |          |
  |   Start AP <---+
  |     |
  |     +---> WebSocket JSON-RPC Server (config)
  |           LED blinking (AP mode)
  |
  +---> mDNS register (_ws._tcp)
        WebSocket JSON-RPC Server (device API)
        LED solid (STA mode)
```

### Communication Protocol

All communication uses **JSON-RPC 2.0** over a persistent **WebSocket** connection on port **81**.

```
Flutter App                                 ESP32
    |                                         |
    |-- ws://ip:81 (connect) --------------> |
    |                                         |
    |-- {"method":"getStatus","id":1}  ----> |
    |                                         |
    | <---- {"result":{"mode":"AP",...},"id":1}|
    |                                         |
    |   (connection stays open for more RPCs) |
```

The Flutter app connects using `WebSocketChannel` and wraps it with `JsonRpcClient`:

```dart
final channel = WebSocketChannel.connect(Uri.parse('ws://$ip:81'));
await channel.ready;
final client = JsonRpcClient(channel);
```

### WiFi Mode

The firmware uses `WIFI_AP_STA` (dual mode) so both station and access point interfaces are available simultaneously.

| Mode | Purpose | IP Address | WebSocket URL |
|------|---------|------------|---------------|
| **STA** (Station) | Connects to a WiFi router | Assigned by DHCP | `ws://<dhcp_ip>:81` |
| **AP** (Access Point) | Fallback hotspot for initial setup | `192.168.4.1` (static) | `ws://192.168.4.1:81` |

---

## Project Structure

```
hotspot/
├── platformio.ini        # Build config: upesy_wroom, ArduinoJson v7, WebSockets
├── lib/
│   └── README.md         # This file
├── src/
│   └── main.cpp          # Complete firmware (single-file)
├── include/
├── test/
└── .vscode/
```

### Dependencies

| Library | Version | Purpose |
|---------|---------|---------|
| Arduino (framework) | — | Core ESP32 Arduino framework |
| WiFi.h | Built-in | WiFi STA/AP management |
| ESPmDNS.h | Built-in | mDNS responder and service registration |
| Preferences.h | Built-in | NVS (Non-Volatile Storage) key-value store |
| ArduinoJson | ^7 | JSON-RPC message serialization/deserialization |
| WebSockets (links2004) | ^2.4.0 | WebSocket server (transport for JSON-RPC) |

### Board Configuration

| Parameter | Value |
|-----------|-------|
| Board | `upesy_wroom` (ESP-WROOM-32) |
| Framework | Arduino |
| Platform | espressif32 |
| Monitor baud | 115200 |
| LED pin | GPIO 2 (built-in) |
| WebSocket port | 81 |

---

## Boot Flow (Detailed)

1. **Serial init** — `115200` baud, 500ms settle delay
2. **LED init** — GPIO 2 configured as output, set LOW
3. **Device name** — generated as `iotnode_<chip_id>` (last 2 bytes of MAC in hex)
4. **Load credentials** — reads `ssid` and `password` from NVS namespace `"wifi"`
5. **STA attempt** — if credentials exist, calls `WiFi.begin()` with 10s timeout
6. **If STA succeeds**:
   - Sets `currentMode = "STA"`
   - LED set solid HIGH
   - Starts mDNS: `iotnode_<chip_id>.local` with `_ws._tcp` service on port 81
7. **If STA fails (or no credentials)**:
   - Sets `currentMode = "AP"`
   - Starts softAP: SSID `IOTNODE_SETUP`, password `12345678`
   - Configures static IP `192.168.4.1`
   - LED blinks at 500ms interval
8. **WebSocket server starts** — listens on port 81 in both modes
9. **Main loop** — runs `ws.loop()`, LED blink (AP), deferred reboot, auto-reconnect (STA)

---

## Function Summary

### Core Setup

| Function | Signature | Description |
|----------|-----------|-------------|
| `setup()` | `void setup()` | Arduino entry point. Initializes serial, LED, device name, WiFi, and WebSocket server. |
| `loop()` | `void loop()` | Main loop. Runs WebSocket event loop, AP LED blink, deferred reboot, and STA auto-reconnect (every 30s). |

### WiFi Management

| Function | Signature | Description |
|----------|-----------|-------------|
| `setupWiFi()` | `void setupWiFi()` | Orchestrates WiFi initialization. Sets `WIFI_AP_STA` mode, loads NVS credentials, decides STA vs AP. |
| `startSTA()` | `bool startSTA(const String& ssid, const String& password)` | Attempts station connection with 10s timeout. Returns `true` on success. Blocking with 250ms poll interval. |
| `startAP()` | `void startAP()` | Configures and starts the software access point with static IP `192.168.4.1`. |

### Network Services

| Function | Signature | Description |
|----------|-----------|-------------|
| `setupMDNS()` | `void setupMDNS()` | Starts mDNS responder with hostname `iotnode_<chip_id>` and registers `_ws._tcp` service on port 81. Only called in STA mode. |
| `setupWebSocket()` | `void setupWebSocket()` | Initializes the WebSocketsServer on port 81 and registers the event handler. |

### WebSocket Event Handler

| Function | Signature | Description |
|----------|-----------|-------------|
| `onWebSocketEvent()` | `void onWebSocketEvent(uint8_t clientNum, WStype_t type, uint8_t* payload, size_t length)` | Handles WebSocket lifecycle events: `WStype_CONNECTED`, `WStype_DISCONNECTED`, `WStype_TEXT`. Routes text messages to the JSON-RPC dispatcher. |

### JSON-RPC Dispatcher

| Function | Signature | Description |
|----------|-----------|-------------|
| `handleRpcMessage()` | `void handleRpcMessage(uint8_t clientNum, const char* payload)` | Parses incoming JSON-RPC 2.0 message, validates structure, dispatches to the correct method handler. Sends response back to the specific WebSocket client. |

### JSON-RPC Method Handlers

| Function | Signature | RPC Method | Description |
|----------|-----------|------------|-------------|
| `rpcGetStatus()` | `JsonDocument rpcGetStatus(const JsonDocument& params)` | `getStatus` | Returns device mode, IP, name, and WiFi info (SSID/RSSI in STA mode). |
| `rpcSetWifi()` | `JsonDocument rpcSetWifi(const JsonDocument& params)` | `setWifi` | Saves WiFi credentials to NVS. ESP32 reboots 500ms after response is sent. |
| `rpcScanNetworks()` | `JsonDocument rpcScanNetworks(const JsonDocument& params)` | `scanNetworks` | Scans all WiFi channels and returns list of nearby networks with SSID, RSSI, and encryption type. |

### JSON-RPC Response Helpers

| Function | Signature | Description |
|----------|-----------|-------------|
| `sendRpcResult()` | `void sendRpcResult(uint8_t clientNum, int id, const JsonDocument& result)` | Wraps result in a JSON-RPC 2.0 success response and sends it as WebSocket text frame. |
| `sendRpcError()` | `void sendRpcError(uint8_t clientNum, int id, int code, const char* message)` | Wraps error in a JSON-RPC 2.0 error response and sends it as WebSocket text frame. |

### Utilities

| Function | Signature | Description |
|----------|-----------|-------------|
| `blinkLED()` | `void blinkLED()` | Non-blocking 500ms LED toggle using `millis()`. Called in loop during AP mode. |
| `getChipIdHex()` | `String getChipIdHex()` | Returns last 2 bytes of the ESP32 eFuse MAC as a 4-character hex string (e.g., `"ad7c"`). |

---

## JSON-RPC 2.0 API Reference

### Transport

| Property | Value |
|----------|-------|
| Protocol | WebSocket (`ws://`) |
| Port | 81 |
| Message format | JSON-RPC 2.0 text frames |

All messages follow the [JSON-RPC 2.0 specification](https://www.jsonrpc.org/specification). The WebSocket connection is persistent — connect once and send multiple RPC calls.

### Available Methods

| Method | Params | Description |
|--------|--------|-------------|
| `getStatus` | none | Get device status |
| `setWifi` | `{ssid, password}` | Save WiFi credentials and reboot |
| `scanNetworks` | none | Scan nearby WiFi networks |

---

### Method: `getStatus`

Returns the current device status.

**Request:**
```json
{
  "jsonrpc": "2.0",
  "method": "getStatus",
  "params": {},
  "id": 1
}
```

**Response (AP mode):**
```json
{
  "jsonrpc": "2.0",
  "result": {
    "mode": "AP",
    "ip": "192.168.4.1",
    "device": "iotnode_ad7c"
  },
  "id": 1
}
```

**Response (STA mode):**
```json
{
  "jsonrpc": "2.0",
  "result": {
    "mode": "STA",
    "ip": "192.168.1.42",
    "device": "iotnode_ad7c",
    "ssid": "MyHomeWiFi",
    "rssi": -45
  },
  "id": 1
}
```

---

### Method: `setWifi`

Saves WiFi credentials to NVS. The device reboots ~500ms after sending the response.

**Request:**
```json
{
  "jsonrpc": "2.0",
  "method": "setWifi",
  "params": {
    "ssid": "MyHomeWiFi",
    "password": "mypassword123"
  },
  "id": 2
}
```

**Success Response:**
```json
{
  "jsonrpc": "2.0",
  "result": {
    "status": "saved",
    "message": "Rebooting..."
  },
  "id": 2
}
```

**Application Error (SSID missing):**
```json
{
  "jsonrpc": "2.0",
  "result": {
    "error": "SSID required"
  },
  "id": 2
}
```

> The reboot is deferred — the JSON-RPC response is sent first, then the ESP32 reboots after 500ms. The WebSocket connection will close when the device restarts.

---

### Method: `scanNetworks`

Scans all WiFi channels and returns nearby networks.

**Request:**
```json
{
  "jsonrpc": "2.0",
  "method": "scanNetworks",
  "params": {},
  "id": 3
}
```

**Response:**
```json
{
  "jsonrpc": "2.0",
  "result": {
    "networks": [
      {
        "ssid": "MyHomeWiFi",
        "rssi": -42,
        "encryption": "secured"
      },
      {
        "ssid": "OpenCafe",
        "rssi": -68,
        "encryption": "open"
      }
    ],
    "count": 2
  },
  "id": 3
}
```

> Note: Scanning blocks for 2-5 seconds while the radio scans all channels.

---

### JSON-RPC Error Codes

Standard JSON-RPC 2.0 error codes used by the server:

| Code | Message | Cause |
|------|---------|-------|
| `-32700` | Parse error: invalid JSON | Message is not valid JSON |
| `-32600` | Invalid request: missing jsonrpc 2.0 | `jsonrpc` field missing or not `"2.0"` |
| `-32600` | Invalid request: missing method | `method` field missing |
| `-32601` | Method not found | Unknown method name |

---

## Connection Guide

### First-Time Setup (AP Mode)

1. Power on the ESP32 — LED will **blink** (no saved credentials)
2. On your phone, connect to WiFi network:
   - **SSID:** `IOTNODE_SETUP`
   - **Password:** `12345678`
3. Open a WebSocket connection to `ws://192.168.4.1:81`
4. Scan available networks:
   ```json
   {"jsonrpc":"2.0","method":"scanNetworks","params":{},"id":1}
   ```
5. Pick a network from the result and send credentials:
   ```json
   {"jsonrpc":"2.0","method":"setWifi","params":{"ssid":"YourWiFi","password":"YourPass"},"id":2}
   ```
6. The ESP32 sends the response, then reboots and connects to your router — LED turns **solid**

### After Setup (STA Mode)

Once `setWifi` has been called and the device has rebooted into STA mode, it joins your home router's LAN with a **DHCP-assigned (dynamic) IP**. From a phone connected to the same router you have four ways to reach it.

> ⚠️ **Pre-condition: STA mode must be running.** If the saved credentials are wrong or the router is down, `setupWiFi()` falls back to AP mode after the 10s timeout — at that point the device is **not** on the router and none of the methods below will find it. You have to re-provision via the AP flow (`IOTNODE_SETUP` → `192.168.4.1:81`). There is no path that puts the device on the router without STA being active — that is a hard requirement of how WiFi works on the ESP32.

#### 1. mDNS hostname (preferred — no IP required)

The firmware registers a hostname in `setupMDNS()` (only in STA mode):

```cpp
MDNS.begin("iotnode_<chip_id>");        // e.g. iotnode_ad7c
MDNS.addService("ws", "tcp", 81);       // _ws._tcp on port 81
```

Connect by name, not IP:

```dart
final channel = WebSocketChannel.connect(
  Uri.parse('ws://iotnode_ad7c.local:81'),
);
```

The `<chip_id>` is the last 2 bytes of the MAC, printed at boot as `Device name: iotnode_ad7c`. Hard-code it per device, or read it from a previous `getStatus` and cache it.

> Caveat: most iOS versions and some Android versions don't resolve `.local` through the OS DNS path. Use the `multicast_dns` or `bonsoir` Flutter package — see the package table in *Flutter App Integration → mDNS Discovery* below.

#### 2. DNS-SD service browse (preferred when chip_id is unknown)

This is the right call when the phone doesn't yet know which `iotnode_*` device it's looking for — first launch after provisioning, or multiple devices on the LAN. Browse the service type and filter by hostname prefix:

```dart
import 'package:bonsoir/bonsoir.dart';

final discovery = BonsoirDiscovery(type: '_ws._tcp');
await discovery.ready;
await discovery.start();

discovery.eventStream!.listen((event) async {
  final svc = event.service;
  if (svc == null || !svc.name.startsWith('iotnode_')) return;
  if (event.type == BonsoirDiscoveryEventType.discoveryServiceFound) {
    await svc.resolve(discovery.serviceResolver);
  }
  if (event.type == BonsoirDiscoveryEventType.discoveryServiceResolved) {
    final resolved = svc as ResolvedBonsoirService;
    final url = 'ws://${resolved.host}:${resolved.port}'; // dynamic IP resolved here
    // ... open the WebSocket
  }
});
```

This is the cleanest "I don't know the IP, find me the device" path. It still works after the router hands out a new DHCP lease.

#### 3. Router DHCP lease table (manual / debugging)

Open the router admin page → DHCP leases → look for a hostname starting with `iotnode_` or a MAC with an Espressif OUI prefix. Useful when mDNS isn't working and you need to confirm the device is actually online.

#### 4. Ask the device itself

Every `getStatus` reply already contains the current IP — cache it as a fast-path for next time:

```json
{
  "result": { "mode": "STA", "ip": "192.168.1.42", "device": "iotnode_ad7c", ... }
}
```

#### Recommended fallback chain

A robust client should try the cheapest option first and fall back:

```
cached IP from last getStatus
       │ (timeout / refused)
       ▼
mDNS hostname  ws://iotnode_<chip_id>.local:81
       │ (resolver fails / no response)
       ▼
DNS-SD browse for _ws._tcp + hostname prefix "iotnode_"
       │ (no services found)
       ▼
prompt user to check the router (or re-provision via AP)
```

### Flutter App Integration

#### mDNS Discovery

The device registers the mDNS service `_ws._tcp` on port 81. Compatible Flutter packages:

| Package | Platform |
|---------|----------|
| `bonsoir` | Android & iOS |
| `multicast_dns` | Android & iOS |
| `nsd_android` | Android |

Discovery flow:
1. Search for service type `_ws._tcp`
2. Find devices with hostname matching `iotnode_*`
3. Resolve the IP and port (81)
4. Open WebSocket and call `getStatus` to confirm it's your IoT device

#### Using `jsonrpc_client` with WebSocket in Flutter

```dart
import 'package:web_socket_channel/web_socket_channel.dart';
import 'package:jsonrpc_client/jsonrpc_client.dart';

class DeviceConnection {
  late JsonRpcClient _client;

  /// Connect to the ESP32 over WebSocket
  Future<void> connect(String ip, int port) async {
    final url = 'ws://$ip:$port';
    final channel = WebSocketChannel.connect(Uri.parse(url));
    await channel.ready;
    _client = JsonRpcClient(channel);
  }

  /// Get device status
  Future<Map<String, dynamic>> getStatus() async {
    return await _client.call('getStatus');
  }

  /// Scan nearby WiFi networks
  Future<Map<String, dynamic>> scanNetworks() async {
    return await _client.call('scanNetworks');
  }

  /// Save WiFi credentials (device will reboot)
  Future<Map<String, dynamic>> setWifi(String ssid, String password) async {
    return await _client.call('setWifi', {
      'ssid': ssid,
      'password': password,
    });
  }
}

// Usage — AP mode (first-time setup):
final device = DeviceConnection();
await device.connect('192.168.4.1', 81);

final scan = await device.scanNetworks();
for (var net in scan['networks']) {
  print('${net['ssid']} (${net['rssi']} dBm)');
}

await device.setWifi('MyHomeWiFi', 'mypassword123');
// Device reboots — WebSocket will disconnect

// Usage — STA mode (after mDNS discovery):
final device2 = DeviceConnection();
await device2.connect('192.168.1.42', 81);
final status = await device2.getStatus();
print(status['device']); // "iotnode_ad7c"
```

### Resetting WiFi Credentials

To clear saved credentials and return to AP mode, either:
- Call `setWifi` with an invalid SSID so STA fails on reboot
- Or erase NVS via serial: call `prefs.clear()` in a debug build

---

## LED Indicator

| LED State | Meaning |
|-----------|---------|
| **Blinking** (500ms) | AP mode — waiting for setup |
| **Solid ON** | STA mode — connected to WiFi |
| **OFF** | STA mode — connection lost (reconnecting every 30s) |

---

## Configuration Constants

Defined at the top of `src/main.cpp`:

| Constant | Value | Description |
|----------|-------|-------------|
| `AP_SSID` | `"IOTNODE_SETUP"` | Access point SSID |
| `AP_PASSWORD` | `"12345678"` | Access point password |
| `STA_TIMEOUT_MS` | `10000` (10s) | Station connection timeout |
| `LED_PIN` | `2` | Built-in LED GPIO pin |
| `WS_PORT` | `81` | WebSocket server port |
| `RECONNECT_INTERVAL_MS` | `30000` (30s) | Auto-reconnect retry interval |

---

## NVS Storage

Namespace: `"wifi"`

| Key | Type | Description |
|-----|------|-------------|
| `ssid` | String | Saved WiFi network name |
| `password` | String | Saved WiFi password |

Data persists across reboots and power cycles. Stored in the ESP32's flash-based NVS partition.

---

## Build & Flash

```bash
# Compile
pio run

# Upload to connected ESP32
pio run --target upload

# Monitor serial output (115200 baud)
pio device monitor
```

### Expected Serial Output (First Boot)

```
========== IoT Node Booting ==========
Device name: iotnode_ad7c
[WiFi] No saved credentials.
[AP] Starting Access Point...
[AP] SSID: IOTNODE_SETUP  Password: 12345678
[AP] AP started. IP: 192.168.4.1
[WS] WebSocket JSON-RPC server started on port 81
========== Boot Complete ==========
```

### Expected Serial Output (After WiFi Configured)

```
========== IoT Node Booting ==========
Device name: iotnode_ad7c
[WiFi] Saved credentials found for: MyHomeWiFi
[STA] Connecting to WiFi: MyHomeWiFi
.......
[WiFi] Connected! IP: 192.168.1.42
[mDNS] Started: iotnode_ad7c.local
[mDNS] Service: _ws._tcp on port 81
[WS] WebSocket JSON-RPC server started on port 81
========== Boot Complete ==========
```

### Testing with websocat

```bash
# Install: brew install websocat

# Connect to ESP32 in AP mode
websocat ws://192.168.4.1:81

# Then type JSON-RPC messages:
{"jsonrpc":"2.0","method":"getStatus","params":{},"id":1}
{"jsonrpc":"2.0","method":"scanNetworks","params":{},"id":2}
{"jsonrpc":"2.0","method":"setWifi","params":{"ssid":"MyWiFi","password":"pass123"},"id":3}
```

---

## Memory Usage

| Resource | Used | Available | Usage |
|----------|------|-----------|-------|
| RAM | ~47 KB | 320 KB | ~14% |
| Flash | ~820 KB | 1280 KB | ~63% |
