#pragma once
#include <mutex>

namespace mouse_driver {
// Lifecycle/configuration work is serialized separately from hot input and snapshots.
// Acquire only on background threads; never while holding inputDeviceMutex.
inline std::mutex& deviceOperationMutex() {
    static std::mutex mutex;
    return mutex;
}
}
