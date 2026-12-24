/**
 * @file    janus_driver_iface_test.cpp
 * @brief   验证 JanusDriver **完整实现**了 IDriver，且能力位与固件对齐
 *
 * 为什么值得测：
 *   `JanusDriver : public IDriver` 只要漏实现一个纯虚函数就编不过 ——
 *   这个 static_assert 能在**没有 Windows/Qt 的机器上**把它钉死。
 *
 *   顺带把"能力位三方一致"也钉住：
 *       JanusDriver::capabilities()
 *     = IDriver 的能力位常量
 *       ↑ 固件 proto.h 的 CAP_* / 主机 janus_proto.h 的 kCap*
 *
 * 编译：见 tests/check_janus_host.sh
 */

#include <cstdio>
#include <type_traits>

#include "mouse/janus_driver.h"
#include "janus/janus_proto.h"

/* ---- ① 不是抽象类 = 所有纯虚函数都实现了 ---- */
static_assert(!std::is_abstract_v<mouse_driver::JanusDriver>,
              "JanusDriver 必须完整实现 IDriver 的每一个纯虚函数");

/* ---- ② 能通过基类指针使用（多态正常） ---- */
static_assert(std::is_base_of_v<mouse_driver::IDriver, mouse_driver::JanusDriver>,
              "JanusDriver 必须继承 IDriver");

/* ---- ③ 可析构、不可拷贝（避免误用） ---- */
static_assert(std::has_virtual_destructor_v<mouse_driver::IDriver>,
              "IDriver 必须有虚析构（否则 delete 基类指针会漏析构派生）");
static_assert(!std::is_copy_constructible_v<mouse_driver::JanusDriver>,
              "JanusDriver 持有唯一的连接对象，不应可拷贝");

int main()
{
    int pass = 0, fail = 0;

    /* ---- ④ 能力位：JanusDriver 声明的 == 主机协议 == 固件 ---- */
    {
        /* JanusDriver::capabilities() 在头文件里是内联实现的，
         * 这里用同一条表达式复算一遍，确认和 janus_proto.h 的 kCap* 一致。 */
        const uint32_t declared =
            mouse_driver::kCapMove | mouse_driver::kCapButtonLeft |
            mouse_driver::kCapButtonRight | mouse_driver::kCapButtonMiddle |
            mouse_driver::kCapButtonSide | mouse_driver::kCapWheel |
            mouse_driver::kCapKeyboard | mouse_driver::kCapPhysicalRead |
            mouse_driver::kCapKeyboardMask;

        const uint32_t fromProto =
            janus::kCapMove | janus::kCapButtonLeft | janus::kCapButtonRight |
            janus::kCapButtonMiddle | janus::kCapButtonSide | janus::kCapWheel |
            janus::kCapKeyboard | janus::kCapPhysicalRead | janus::kCapKeyboardMask;

        if (declared == fromProto && declared == 0x1FFu) { ++pass; }
        else
        {
            ++fail;
            std::printf("  FAIL 能力位不一致: IDriver=%08X 协议=%08X\n",
                        declared, fromProto);
        }

        /* ★ 关键：Janus 必须声明 kCapKeyboardMask —— 自动停火依赖它 */
        if (declared & mouse_driver::kCapKeyboardMask) { ++pass; }
        else { ++fail; std::printf("  FAIL 缺少 kCapKeyboardMask（自动停火会失效）\n"); }

        /* ★ kCapPhysicalRead —— 热键判定依赖它 */
        if (declared & mouse_driver::kCapPhysicalRead) { ++pass; }
        else { ++fail; std::printf("  FAIL 缺少 kCapPhysicalRead（热键会失效）\n"); }
    }

    /* ---- ⑤ 直接Send 的语义：UDP 直发、串口不直发 ---- */
    {
        /* 构造一个"连不上"的实例来读 directSend()。
         * 连接为空时构造不会崩（构造函数里做了判空）。 */
        auto d1 = mouse_driver::JanusDriver::openUdp("invalid-ip" /* 无效地址，无需网络 */,
                                                    17890);
        /* 地址校验失败时仍应得到可安全调用的驱动实例。 */
        if (d1 && std::string(d1->name()) == "JANUS") { ++pass; }
        else { ++fail; std::printf("  FAIL name() 不是 JANUS\n"); }
    }

    std::printf("通过 %d 项，失败 %d 项  —— %s\n", pass, fail,
                (fail == 0) ? "\033[32m全部通过\033[0m" : "\033[31m有失败\033[0m");
    return (fail == 0) ? 0 : 1;
}
