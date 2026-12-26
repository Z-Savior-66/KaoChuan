#pragma once

namespace mouse_driver {
// Wire values: both=0, keyboard only=1, mouse only=2, neither=3.
constexpr unsigned janusManualInputMode(bool mouse, bool keyboard) {
    return (mouse ? 0u : 1u) | (keyboard ? 0u : 2u);
}
constexpr bool janusAllowsManualMouse(unsigned mode) { return (mode & 1u) == 0; }
constexpr bool janusAllowsManualKeyboard(unsigned mode) { return (mode & 2u) == 0; }
}
