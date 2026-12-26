#pragma once

namespace keyboard_input {
// Hardware snapshots describe the mouse connected to that hardware. A zero
// must not veto a separate real local mouse; local reads exclude our SendInput.
inline bool physicalPressed(int deviceState, bool localPhysical)
{
    return deviceState > 0 || localPhysical;
}
}
