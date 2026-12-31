#include "board.h"
#include "../common/axp2101_power.inc"

namespace CLAWD_BOARD {

// The rails go off until PWR is pressed (or USB is plugged in again). The
// chip keeps the shorter press it takes to switch on while it has any power.
void board_power_off(void) {
    auto& pmu = driver_instance<XPowersPMU>();
    pmu.setPowerKeyPressOnTime(XPOWERS_POWERON_128MS);
    pmu.shutdown();
}

}  // namespace CLAWD_BOARD
