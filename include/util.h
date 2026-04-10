#pragma once

#include <Arduino.h>

namespace Util {

// 4-char hex id derived from the last 2 bytes of the chip MAC.
// Stable per device; used to build a human-readable device name.
String chipIdHex();

} // namespace Util
