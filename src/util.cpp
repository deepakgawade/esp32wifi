#include "util.h"

namespace Util {

String chipIdHex() {
  uint64_t mac = ESP.getEfuseMac();
  uint8_t* bytes = reinterpret_cast<uint8_t*>(&mac);
  char id[5];
  snprintf(id, sizeof(id), "%02x%02x", bytes[4], bytes[5]);
  return String(id);
}

} // namespace Util
