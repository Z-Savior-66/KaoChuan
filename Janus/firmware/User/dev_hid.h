/**
 * @file    dev_hid.h
 * @brief   USB 设备输出层 —— 被控机侧的复合键鼠
 *
 * 数据流：
 *     state_take_output()  ──►  EP1（键盘报表）/ EP2（鼠标报表）  ──►  被控机
 *
 * 节拍：由 TIM5 产生上报节拍（8K=125us / 4K=250us / 2K=500us / 1K=1ms）。
 * 定时器负责周期服务与端点忙时的重试。性能模式下，主循环收齐普通注入命令后
 * 还可提前准备空闲端点；两条路径通过 IRQ guard 共享所有权，不覆盖在途报告。
 * 平滑、批量轨迹、静默点击与透传模式继续按原节拍处理。
 */

#ifndef __DEV_HID_H__
#define __DEV_HID_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

#include "gamepad.h"
uint8_t dev_hid_gamepad_set(const uint8_t *config,uint16_t length);
void dev_hid_gamepad_get(uint8_t config[GP_CONFIG_BYTES]);
uint8_t dev_hid_gamepad_controls_set(const uint8_t *data,uint16_t length);
uint8_t dev_hid_gamepad_delays_set(const uint8_t *data,uint16_t length);
uint8_t dev_hid_gamepad_delay_set(const uint8_t *data,uint16_t length);
uint8_t dev_hid_gamepad_inputs_set(const uint8_t *data,uint16_t length);
uint8_t dev_hid_gamepad_response_set(const uint8_t *response,uint16_t length);
uint8_t dev_hid_gamepad_layout(void); /* 0 other mode, 1 base gamepad, 3 swapped */
void     dev_hid_init(void);
void     dev_hid_task(void);
/** Main-loop command path only; bounded and nonblocking. Timer remains fallback. */
void     dev_hid_kick_output(void);
void     dev_hid_set_rate(uint8_t rate);
uint16_t dev_hid_interval_of(uint8_t rate);
void     dev_hid_set_identity(uint16_t vid, uint16_t pid);
void     dev_hid_get_identity(uint16_t *vid, uint16_t *pid);
void     dev_hid_soft_reconnect(void);
uint8_t  dev_hid_is_enumerated(void);
uint8_t  dev_hid_get_interval(void);
uint8_t  dev_hid_get_rate(void);

/** 当前实际的上报节拍（Hz），供日志/诊断 */
uint32_t dev_hid_get_rate_hz(void);

/* ============================================================================
 * 设备身份克隆
 * ============================================================================
 * 三份描述符由谁提供：
 *   · 未克隆（默认）      → 用 usb_desc.c 里自带的（KM002 复合键鼠）
 *   · 克隆可用            → 用 hid_clone.c 消毒后的真设备描述符
 *   · 克隆失败（fail-safe）→ 自动回到自带描述符
 *
 * 官方 USB 栈在枚举期问描述符时，应当调用下面三个 getter，
 * 而不是直接引用 usb_desc.c 的数组。
 */
#include "hid_clone.h"

/** 尝试用主机侧读到的真设备描述符建立克隆；返回是否成功 */
/**
 * @brief 按真设备的描述符与 VID/PID 建一份克隆身份
 * @return 1 = 建好（描述符已切换）；0 = 被拒绝并已回退到自带描述符（有日志）
 * @note   **不**负责软重连：返回后由调用方（dispatch 的延迟重活）重新枚举一次。
 */
uint8_t dev_hid_build_clone(void);

/** 当前是否在用克隆描述符（0 = 用自带） */
uint8_t dev_hid_clone_active(void);

/** 克隆被拒绝时的原因（便于现场排查） */
const char *dev_hid_clone_reason(void);

/** 取设备描述符（18 字节） */
const uint8_t *dev_hid_dev_desc(void);
/** 取配置描述符；*len 返回长度 */
const uint8_t *dev_hid_cfg_desc(uint16_t *len);
/** 取 HID 报表描述符；kind 1=鼠标 2=键盘；*len 返回长度 */
const uint8_t *dev_hid_report_desc(uint8_t kind, uint16_t *len);

/**
 * @brief 按"生效的克隆"把用到的端点真的配置起来（含厂商接口的端点）
 *
 * 不做这一步的话：那些端点只写在描述符里、硬件里没使能，被控机一访问就是
 * **超时**（不是 NAK），驱动那边就"认不出设备"。
 * ★ 本函数**会在 USB 中断里被调用**（总线复位后端点会被重设），
 *   所以里面只做寄存器读改写。
 */
void dev_hid_arm_endpoints(void);
uint8_t dev_hid_usb_speed_mode(void);
uint8_t dev_hid_ep0_size(void);
void dev_hid_endpoint_in_done(uint8_t ep);
uint8_t dev_hid_control_setup(const uint8_t *setup);
uint8_t dev_hid_control_out(const uint8_t *data,uint16_t length);
uint8_t dev_hid_control_in_done(void);
void dev_hid_control_reset(void);
void dev_hid_bus_reset(void);
void dev_hid_endpoint_out(uint8_t ep);

/**
 * @brief 关掉克隆、回到自带身份（上位机切"本地身份"时调）
 * ★ 没有它"关闭克隆"是关不掉的：描述符仍然来自真设备。
 * ★ 只在主循环调用（内部会重设 TIM5 节奏）。
 */
void dev_hid_clear_clone(void);

/* ---- 工作模式（性能 / 透传）---- */

/** 设置工作模式（MODE_PERF / MODE_PASSTHROUGH）；重建克隆由调用方做 */
void dev_hid_set_mode(uint8_t mode);
uint8_t dev_hid_get_mode(void);

/** 当前生效的输出间隔（bInterval）：性能=我们的档位，透传=真设备的 */
uint8_t dev_hid_get_effective_interval(void);

/** 按"当前生效的间隔"重设输出节拍（只在主循环调用） */
void dev_hid_update_rate(void);

const uint8_t *dev_hid_hid_desc_for_iface(uint8_t iface_num, uint16_t *len);

/** MS OS 的 0xEE 字符串（WinUSB 绑定用）；没有则 NULL */
const uint8_t *dev_hid_os_string_desc(uint16_t *len);

/** MS OS 的扩展兼容 ID（req_code 必须等于真设备的厂商请求码、index = 4） */
const uint8_t *dev_hid_os_compat_desc(uint8_t req_code, uint16_t index, uint16_t *len);

/** 这个接口是鼠标 / 键盘吗（按 bInterfaceProtocol 判断） */
uint8_t dev_hid_iface_is_mouse(uint8_t iface_num);
uint8_t dev_hid_iface_is_keyboard(uint8_t iface_num);

/**
 * @brief 按**接口号**取该接口的报表描述符
 * @return NULL = 该接口不是键盘/鼠标（辅助接口，我们不为它提供报表）
 *
 * ★ 官方设备栈只给接口号（wIndex）。按"协议猜 0=键盘 1=鼠标"只对我们自带的
 *   布局成立；克隆之后接口编号来自真设备，猜错就会把键盘的报表答给鼠标接口。
 */
const uint8_t *dev_hid_report_desc_for_iface(uint8_t iface_num, uint16_t *len);

/**
 * @brief 取字符串描述符（主机发 GET_DESCRIPTOR(STRING, index) 时调）
 *
 * 取值顺序：
 *   1. 克隆中该索引存在 → 给**真设备的**（厂商名/产品名是原样的）
 *   2. 否则用自带的（索引 0~3）
 *   3. 再否则给一个**合法的空字符串**（bLength=2）——
 *      ★ 绝不 STALL：缺一个字符串不值得让整个枚举失败。
 *
 * 官方设备栈在响应 STRING 请求处改调本函数。
 */
const uint8_t *dev_hid_string_desc(uint8_t index, uint16_t *len);

#ifdef __cplusplus
}
#endif
#endif /* __DEV_HID_H__ */
