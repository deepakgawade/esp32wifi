#pragma once

#include <stdint.h>

// Forward declaration to keep ESPAsyncWebServer.h out of the public API.
class AsyncWebSocketClient;

// Thin AsyncWebSocket transport layer.
//
// Responsibilities:
//   * Own the AsyncWebServer + AsyncWebSocket instances.
//   * Translate raw WS events into calls on the RPC dispatcher.
//   * Expose a client-by-id lookup so deferred responses (async scan) can
//     find the originating client after a loop tick or two.
namespace WsServer {

void begin();

// Periodic housekeeping — drops clients that fell off the network.
void loop();

// Lookup a client by its library-assigned id. Returns nullptr if the
// client has since disconnected. Used by deferred RPC responses.
AsyncWebSocketClient* client(uint32_t id);

} // namespace WsServer
