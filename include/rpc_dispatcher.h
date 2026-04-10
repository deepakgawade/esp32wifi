#pragma once

#include <stddef.h>
#include <stdint.h>

class AsyncWebSocketClient;

// JSON-RPC 2.0 protocol layer.
//
// Keeps the wire format, method registry, and deferred (async scan)
// response state in one place. Transport-agnostic in principle — the
// only coupling to WsServer is the client lookup used to emit deferred
// scan responses.
//
// Supported methods:
//   * getStatus     — synchronous
//   * setWifi       — synchronous (triggers deferred reboot)
//   * scanNetworks  — async (response emitted from Rpc::loop)
namespace Rpc {

// Process one inbound WebSocket text frame. Called from WsServer.
void handleMessage(AsyncWebSocketClient* client, uint8_t* data, size_t len);

// Periodic pump: emits deferred responses (currently only WiFi scan).
void loop();

} // namespace Rpc
