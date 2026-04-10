#include "app_state.h"

namespace AppState {

String        deviceName;
String        currentMode;
String        currentIP;
bool          pendingReboot     = false;
unsigned long rebootRequestTime = 0;

} // namespace AppState
