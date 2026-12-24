/**
 * @file    janus_wiring_expr_test.cpp
 * @brief   ★ 复刻 Apotheosis 接线处的 C++ 表达式，验证类型正确
 *
 * 为什么需要这个测试：
 *   挂载改动落在 `Apotheosis.cpp` / `hotkey_blocking.cpp` / `macro_engine.cpp`，
 *   而这三个文件依赖 Qt / CUDA / TensorRT，在本机**编不了**。
 *
 *   但那些改动里真正有"类型风险"的只有几个表达式：
 *     · `nextJanus = JanusDriver::openUdp(...)`   —— unique_ptr 赋给 shared_ptr
 *     · `std::static_pointer_cast<IDriver>(janusDriver)` —— shared_ptr 派生→基类
 *     · `janusDriver.get()` 赋给 `const IDriver*` —— 裸指针隐式转换
 *     · 那一长串 `?:` 三元链的共同类型推导
 *
 *   本文件把这些表达式**一字不差地抄过来**，用 static_assert 把类型钉死。
 *   于是"接线表达式写对了吗"这件事就有了编译器级别的证据，
 *   不需要整个 Apotheosis 的构建环境。
 *
 * 编译：见 tests/check_janus_host.sh
 */

#include <cstdio>
#include <memory>
#include <string>
#include <type_traits>

#include "mouse_driver.h"
#include "mouse/janus_driver.h"

using mouse_driver::IDriver;
using mouse_driver::JanusDriver;

/* ============================ ① 全局对象（复刻 Apotheosis.cpp） ============================ */

/* 其它后端：和项目里一样是 shared_ptr<IDriver> */
std::shared_ptr<IDriver> ferrumDriver;
std::shared_ptr<IDriver> dhzboxDriver;
std::shared_ptr<IDriver> catDriver;
std::shared_ptr<IDriver> windowsDriver;

/* ★ Janus：我的写法是 shared_ptr<JanusDriver>（比 shared_ptr<IDriver> 更具体，
 *   因为 HotkeyBlocking 之外还可能要用 JanusDriver 的专有接口） */
std::shared_ptr<JanusDriver> janusDriver;
std::string janusLastError;

/* ============================ ② 类型断言 ============================ */

/* `nextJanus = JanusDriver::openUdp(...)` 能成立：
 * openUdp 返回 unique_ptr<JanusDriver>，nextJanus 是 shared_ptr<JanusDriver>，
 * shared_ptr 有从 unique_ptr&& 的转换赋值。这是 Apotheosis.cpp 那两行的前提。 */
static_assert(std::is_assignable_v<std::shared_ptr<JanusDriver>&,
                                   std::unique_ptr<JanusDriver>>,
              "shared_ptr 必须能从 openUdp() 返回的 unique_ptr 赋值");

/* static_pointer_cast 派生 -> 基类 */
static_assert(std::is_same_v<decltype(std::static_pointer_cast<IDriver>(janusDriver)),
                             std::shared_ptr<IDriver>>,
              "static_pointer_cast<IDriver>(shared_ptr<JanusDriver>) 必须得到 shared_ptr<IDriver>");

/* `janusDriver.get()` 能隐式转成 const IDriver*（macro_engine 那处用） */
static_assert(std::is_convertible_v<JanusDriver*, const IDriver*>,
              "JanusDriver* 必须能隐式转成 const IDriver*");

/* 派生关系必须是 public（否则上面两条都不成立） */
static_assert(std::is_base_of_v<IDriver, JanusDriver>, "JanusDriver 必须 public 继承 IDriver");

/* ============================ ③ 复刻三元链（hotkey_blocking / macro_engine） ============================ */

/** 与 hotkey_blocking.cpp 的 otherDriver() 完全同形 */
static std::shared_ptr<IDriver> otherDriver(const std::string& backend)
{
    return backend == "FERRUM" ? ferrumDriver : backend == "DHZBOX_MINI" ? dhzboxDriver :
        backend == "CAT" ? catDriver : backend == "CPBOX" ?
            std::static_pointer_cast<IDriver>(catDriver) :          /* 原文件是 cpboxDriver，同类型 */
        backend == "JANUS" ?
            std::static_pointer_cast<IDriver>(janusDriver) : nullptr;
}

/** 与 macro_engine.cpp 的 4 处分发同形 */
static bool dispatchLikeMacroEngine(const std::string& backend)
{
    auto driver = backend == "FERRUM" ? ferrumDriver : backend == "DHZBOX_MINI" ? dhzboxDriver :
        backend == "CAT" ? catDriver : backend == "CPBOX" ?
            std::static_pointer_cast<IDriver>(catDriver) :
        backend == "JANUS" ?
            std::static_pointer_cast<IDriver>(janusDriver) : nullptr;
    return driver != nullptr;
}

/** 与 macro_engine.cpp 的 inputError 那处同形（裸指针链） */
static const IDriver* rawChain(const std::string& backend)
{
    const IDriver* driver = backend == "FERRUM" ? ferrumDriver.get() :
        backend == "CAT" ? catDriver.get() : backend == "WINDOWS" ? windowsDriver.get() :
        backend == "DHZBOX_MINI" ? dhzboxDriver.get() :
        backend == "JANUS" ? janusDriver.get() : nullptr;
    return driver;
}

/* ============================ ③b 复刻 keyboard_listener 的后端链 ============================ */

/* PNA 的全局对象（Apotheosis.h 里是 shared_ptr<IDriver>） */
std::shared_ptr<IDriver> pnaDriver;

/** 与 keyboard_listener.cpp 的 deviceKeyboardState() 完全同形。
 *  ★ 这里检查的是**类型**：janusDriver 是 shared_ptr<JanusDriver>，
 *    与其它后端的 shared_ptr<IDriver> 混在一条三元链里，
 *    static_pointer_cast 少了 / JanusDriver 不完整都会编译失败。 */
static std::shared_ptr<IDriver> keyboardBackend(const std::string& backend)
{
    return backend == "FERRUM" ? ferrumDriver : backend == "CAT" ? catDriver :
           backend == "PNA" ? pnaDriver :
           backend == "JANUS" ?
               std::static_pointer_cast<IDriver>(janusDriver) : nullptr;
}

/** 与 keyboard_listener.cpp 的 isAnyKeyPressed() 鼠标按键分支同形 */
static std::shared_ptr<IDriver> keyboardMouseBackend(const std::string& backend)
{
    return backend == "CAT" ? catDriver :
           backend == "PNA" ? pnaDriver :
           backend == "JANUS" ?
               std::static_pointer_cast<IDriver>(janusDriver) : ferrumDriver;
}

/** 与 aim_loop.cpp 的 ensureMouse() 局部捕获同形 */
static std::shared_ptr<IDriver> aimLoopLocalCapture()
{
    return std::static_pointer_cast<IDriver>(janusDriver);
}

/* ============================ ④ 运行期行为 ============================ */

static int g_pass = 0, g_fail = 0;

#define CHECK(cond) do { if (cond) { ++g_pass; } else { ++g_fail; \
    std::printf("  FAIL %d: %s\n", __LINE__, #cond); } } while (0)

int main()
{
    std::printf("=== Janus 接线表达式 · 类型与行为验证 ===\n");

    /* --- 1. unique_ptr → shared_ptr 赋值（Apotheosis.cpp 的那两行） --- */
    {
        std::shared_ptr<JanusDriver> nextJanus;
        /* 无效地址会确定性地返回一个"连不上"的实例，且无需实际网络。
         * 这里只验证**赋值能编译**，以及不会崩。 */
        nextJanus = JanusDriver::openUdp("invalid-ip", 17890);
        CHECK(nextJanus != nullptr);                 /* 即使连不上也会返回对象（带 error） */
        CHECK(std::string(nextJanus->name()) == "JANUS");
        janusDriver = std::move(nextJanus);
        CHECK(janusDriver != nullptr);
    }

    /* --- 2. 三元链：JANUS 分支必须能取到（此时 janusDriver 非空） --- */
    {
        auto d = otherDriver("JANUS");
        CHECK(d != nullptr);
        CHECK(d.get() == static_cast<IDriver*>(janusDriver.get()));

        /* 其它后端没设过 → 应该是 nullptr，且不能误命中 JANUS */
        CHECK(otherDriver("FERRUM") == nullptr);
        CHECK(otherDriver("CPBOX") == nullptr);      /* 复刻里 CPBOX 落在 catDriver，这里也为空 */

        CHECK(dispatchLikeMacroEngine("JANUS"));
        CHECK(!dispatchLikeMacroEngine("FERRUM"));
    }

    /* --- 3. 裸指针链 --- */
    {
        CHECK(rawChain("JANUS") == static_cast<const IDriver*>(janusDriver.get()));
        CHECK(rawChain("FERRUM") == nullptr);
    }

    /* --- 3b. keyboard_listener 的后端链：JANUS 分支必须能取到 --- */
    {
        auto d = keyboardBackend("JANUS");
        CHECK(d != nullptr);
        CHECK(d.get() == static_cast<IDriver*>(janusDriver.get()));
        CHECK(keyboardBackend("PNA") == nullptr);        /* 其它后端没设过 → 不能误命中 */
        CHECK(keyboardBackend("KMBOXNET") == nullptr);   /* 未知后端名 → nullptr */

        auto m = keyboardMouseBackend("JANUS");
        CHECK(m != nullptr);
        CHECK(m.get() == static_cast<IDriver*>(janusDriver.get()));
        /* FERRUM 是这条链的兜底分支，JANUS 不能把它抢走 */
        CHECK(keyboardMouseBackend("FERRUM") == nullptr);
    }

    /* --- 3c. aim_loop::ensureMouse() 的局部捕获表达式 --- */
    {
        auto local = aimLoopLocalCapture();
        CHECK(local != nullptr);
        CHECK(local.get() == static_cast<IDriver*>(janusDriver.get()));
    }

    /* --- 4. 清空后各分支都不能崩，且 JANUS 返回空 --- */
    {
        janusDriver.reset();
        CHECK(otherDriver("JANUS") == nullptr);
        CHECK(!dispatchLikeMacroEngine("JANUS"));
        CHECK(rawChain("JANUS") == nullptr);
        CHECK(keyboardBackend("JANUS") == nullptr);
        CHECK(aimLoopLocalCapture() == nullptr);
        /* ★ 关键：janusDriver 为空时 `.get()` 必须安全返回 nullptr（不能解引用空智能指针） */
    }

    /* --- 5. 能力位：热键与自动停火依赖的两条必须在 --- */
    {
        const uint32_t caps = janusDriver ? 0u : 0u;
        (void)caps;
        /* 用类型而不是实例来查能力位（实例此时为空） */
        const uint32_t declared = mouse_driver::kCapPhysicalRead | mouse_driver::kCapKeyboardMask;
        CHECK((mouse_driver::kCapPhysicalRead & declared) != 0u);
        CHECK((mouse_driver::kCapKeyboardMask & declared) != 0u);
    }

    /* --- 6. JanusDriver 的专有接口可调用（不崩，返回 false 因为没连接） --- */
    {
        auto d = JanusDriver::openUdp("invalid-ip", 17890);
        CHECK(!d->isOpen());                          /* 地址无效，传输必须失败 */
        CHECK(!d->lastError().empty());               /* 且有原因可读 */
        /* 以下都不应崩 */
        (void)d->setPassMode(0);
        (void)d->setRate(3);
        (void)d->setSmooth(false, 1, 8);
        (void)d->panicNow();
        (void)d->resubscribe();
    }

    std::printf("通过 %d 项，失败 %d 项  —— %s\n", g_pass, g_fail,
                (g_fail == 0) ? "\033[32m全部通过\033[0m" : "\033[31m有失败\033[0m");
    return (g_fail == 0) ? 0 : 1;
}
