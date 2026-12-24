// 看门狗：注册表被改回、任务被删、端口掉线，都在这里拉回来。
#pragma once

#include <atomic>
#include <functional>

namespace bh {

class Watchdog {
public:
    using EnsureFn = std::function<void()>;

    // 阻塞运行；stop 置 true 后返回。
    void Run(const EnsureFn& ensure, const std::atomic<bool>& stop);
};

}  // namespace bh
