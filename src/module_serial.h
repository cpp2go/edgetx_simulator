#pragma once

#include <string>

namespace module_serial {

// Installs the firmware aux-serial sink. Call before simu::start().
void init();
void shutdown();

// Optional fixed ports ("COM3"). Empty means pick by USB vendor id the way
// the radio uses: Espressif 303A is the internal module, CH340 is the external one.
void setForcedPort(bool internal, const std::string& com);

// One status line for the window.
std::string status();

// Faceplate badge: "CRSF 未连接", or "CRSF COMx" once that slot's port is open.
std::string linkBadge();

}  // namespace module_serial
