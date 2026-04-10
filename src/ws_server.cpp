#include "ws_server.h"

#include <Arduino.h>
#include <ESPAsyncWebServer.h>

#include "config.h"
#include "rpc_dispatcher.h"

namespace {

// ---------- Transport instances (program-lifetime) ----------

AsyncWebServer    server(Config::WS_PORT);
AsyncWebSocket    wsEndpoint("/");

// ---------- Event handler ----------

void onWsEvent(AsyncWebSocket* /*server*/, AsyncWebSocketClient* client,
               AwsEventType type, void* arg, uint8_t* data, size_t len) {
  switch (type) {
    case WS_EVT_CONNECT:
      // Enable server-initiated pings. The lib defaults this to 0 (no
      // pings), which lets NAT/routers silently reap idle sockets and
      // shows up later as a mysterious disconnect.
      client->keepAlivePeriod(Config::WS_KEEPALIVE_SECONDS);
      Serial.printf("[WS] Client #%u connected from %s (heap=%u)\n",
                    client->id(),
                    client->remoteIP().toString().c_str(),
                    static_cast<unsigned>(ESP.getFreeHeap()));
      break;

    case WS_EVT_DISCONNECT:
      // The lib does NOT pass close code/reason into WS_EVT_DISCONNECT;
      // it fires WS_EVT_ERROR first when the peer sends a close frame
      // with reasonCode > 1001. So any [WS][ERR] line immediately above
      // this is the reason.
      Serial.printf("[WS] Client #%u disconnected (heap=%u, clients=%u)\n",
                    client->id(),
                    static_cast<unsigned>(ESP.getFreeHeap()),
                    static_cast<unsigned>(wsEndpoint.count()));
      break;

    case WS_EVT_DATA: {
      AwsFrameInfo* info = static_cast<AwsFrameInfo*>(arg);
      // Single-frame unfragmented text frames only. JSON-RPC requests
      // here are tiny so this is fine. Reassembly would be needed only
      // for >1 KB requests.
      if (info->final && info->index == 0 && info->len == len &&
          info->opcode == WS_TEXT) {
        Rpc::handleMessage(client, data, len);
      } else {
        Serial.printf("[WS] Client #%u dropped frame "
                      "(final=%u idx=%llu len=%llu opcode=%u chunk=%u)\n",
                      client->id(),
                      info->final,
                      static_cast<unsigned long long>(info->index),
                      static_cast<unsigned long long>(info->len),
                      info->opcode,
                      static_cast<unsigned>(len));
      }
      break;
    }

    case WS_EVT_ERROR: {
      // arg points to a uint16_t reasonCode; data is the (non-null-terminated)
      // reason string from the peer's close frame.
      const uint16_t reasonCode = arg ? *static_cast<uint16_t*>(arg) : 0;
      String reason;
      if (data && len > 0) {
        reason = String(reinterpret_cast<const char*>(data)).substring(0, len);
      }
      Serial.printf("[WS][ERR] Client #%u code=%u reason=\"%s\"\n",
                    client->id(), reasonCode, reason.c_str());
      break;
    }

    case WS_EVT_PONG:
      // Useful when chasing a "did the link die" question.
      Serial.printf("[WS] Client #%u pong (%u bytes)\n",
                    client->id(), static_cast<unsigned>(len));
      break;
  }
}

} // namespace

namespace WsServer {

void begin() {
  wsEndpoint.onEvent(onWsEvent);
  server.addHandler(&wsEndpoint);
  server.begin();
  Serial.printf("[WS] AsyncWebSocket server started on port %u\n",
                static_cast<unsigned>(Config::WS_PORT));
}

void loop() {
  wsEndpoint.cleanupClients();
}

AsyncWebSocketClient* client(uint32_t id) {
  return wsEndpoint.client(id);
}

} // namespace WsServer
