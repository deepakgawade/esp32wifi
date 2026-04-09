# Fixes — 2026-04-09

Three changes to `src/main.cpp` this session: a feature alignment with the Flutter `NetworkInfo` model, a near-regression of the WiFi-scan-fail bug, and a small ArduinoJson v7 deprecation cleanup.

---

## 1. `scanNetworks` response now matches the Flutter `NetworkInfo` model

### Motivation

The Flutter app uses a freezed model:

```dart
const factory NetworkInfo({
  required String ssid,
  required String encryptType,
  required int    rssi,
  required String bssid,
  required int    channel,
  @Default(false) bool hidden,
  @Default(false) bool current,
});
```

The firmware was only emitting `ssid`, `rssi`, and `encryption` (a coarse `"open"`/`"secured"` string). Decoding into `NetworkInfo` therefore failed on the missing/renamed required fields.

### Change

In `processScanResults()` (`src/main.cpp`), each network entry in `result.networks[]` now emits all seven fields:

```json
{
  "ssid": "MyWiFi",
  "encryptType": "wpa2",
  "rssi": -54,
  "bssid": "AA:BB:CC:DD:EE:FF",
  "channel": 6,
  "hidden": false,
  "current": true
}
```

| Field         | Source                                      | Notes |
|---------------|---------------------------------------------|-------|
| `ssid`        | `WiFi.SSID(i)`                              | Empty for hidden APs (which are filtered out — see #2) |
| `encryptType` | `encryptTypeToString(WiFi.encryptionType(i))` | New helper, see below |
| `rssi`        | `WiFi.RSSI(i)`                              | dBm, signed |
| `bssid`       | `WiFi.BSSIDstr(i)`                          | Uppercase colon-separated MAC |
| `channel`     | `WiFi.channel(i)`                           | 1–13 (region dependent) |
| `hidden`      | `ssid.length() == 0`                        | Always `false` in practice — see #2 |
| `current`     | `staConnected && bssid.equalsIgnoreCase(currentBssid)` | `currentBssid` is snapshotted from `WiFi.BSSIDstr()` once before the loop |

### New helper: `encryptTypeToString()`

Maps ESP-IDF's `wifi_auth_mode_t` enum to a stable lowercase string the Dart side can decode:

| ESP-IDF enum                | String              |
|-----------------------------|---------------------|
| `WIFI_AUTH_OPEN`            | `"open"`            |
| `WIFI_AUTH_WEP`             | `"wep"`             |
| `WIFI_AUTH_WPA_PSK`         | `"wpa"`             |
| `WIFI_AUTH_WPA2_PSK`        | `"wpa2"`            |
| `WIFI_AUTH_WPA_WPA2_PSK`    | `"wpa_wpa2"`        |
| `WIFI_AUTH_WPA2_ENTERPRISE` | `"wpa2_enterprise"` |
| `WIFI_AUTH_WPA3_PSK`        | `"wpa3"`            |
| `WIFI_AUTH_WPA2_WPA3_PSK`   | `"wpa2_wpa3"`       |
| `WIFI_AUTH_WAPI_PSK`        | `"wapi"`            |
| anything else               | `"unknown"`         |

> **Breaking change**: the old `encryption` field is gone. Anything still reading `result.networks[i].encryption` needs to be updated to `encryptType`.

> **Note**: `lib/README.md` still documents the old `{ssid, rssi, encryption}` shape on the `scanNetworks` example. Update it next time you touch that file.

---

## 2. Regression caught: `show_hidden=true` re-triggers `WIFI_SCAN_FAILED (-2)`

### What happened

To make the new `hidden` field meaningful, the first version of the fix flipped `WiFi.scanNetworks(..., show_hidden=true, passive=true, ...)`. On the device this immediately failed:

```
[Scan] Starting async WiFi scan...
[Scan] Scan failed (code -2)
```

### Root cause

Same family of bug as the active-scan failure documented in the project memory. ESP-IDF transmits **probe requests** whenever `show_hidden` is set — probes are the only way to elicit a response from APs that omit their SSID from beacons, so the `passive=true` flag is effectively ignored when `show_hidden=true`.

Probe-request transmission while the softAP is busy serving a connected client (a provisioning phone, for instance) channel-hops the radio away from the AP's fixed channel and the driver aborts the scan with `WIFI_SCAN_FAILED (-2)`. Identical mechanism to the original "WiFi scan failed during AP-mode provisioning" bug.

### Resolution

Reverted to `show_hidden=false`. Trade-off: hidden APs do not appear in scan results during AP-mode provisioning, so the `hidden` field is always `false`. The Dart `NetworkInfo` model defaults `hidden` to `false` anyway, so the model still decodes cleanly — we just can't surface hidden networks.

Inline comment in `startScan()` explains *why* `show_hidden` cannot be flipped on, and the project memory (`project_async_websocket_quirks.md`) was extended with a new bullet #6 capturing this gotcha so a future edit doesn't repeat the mistake.

---

## 3. ArduinoJson v7 deprecation cleanup

GCC was warning on `src/main.cpp:318` (the post-`setWifi` reboot trigger):

```
warning: 'bool ArduinoJson::JsonDocument::containsKey(TChar*) const' is deprecated:
         use doc["key"].is<T>() instead
```

Pre-existing — not introduced by this session, but surfaced in the build log. Trivial replacement:

```cpp
// before
if (result.containsKey("status") && strcmp(result["status"], "saved") == 0) {

// after
if (result["status"].is<const char*>() && strcmp(result["status"], "saved") == 0) {
```

Same semantics (presence + string-typed), warning gone.

---

## Verification

Re-flash and run the bench tool:

```bash
python tools/ws_debug.py --host 192.168.4.1 -v scan
python tools/ws_debug.py --host 192.168.4.1 -v smoke   # also re-checks the post-scan WS-liveness regression
```

Each entry in `result.networks[]` should now contain all seven `NetworkInfo` fields, and `[Scan] Scan failed (code -2)` should not reappear in the serial log.
