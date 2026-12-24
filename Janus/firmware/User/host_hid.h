/**
 * @file    host_hid.h
 * @brief   USB 主机层 —— 读真实键鼠（透传的数据来源）
 *
 * 硬件：USB2 控制器（板上的双头 Type-A，经 CH334P HUB）
 * 职责：只做"读 + 写入 state"，**不做任何过滤、平滑、合并** ——
 *       过滤是 state.c 的事（架构契约 R1/R2），这里越权会导致屏蔽语义错乱。
 */

#ifndef __HOST_HID_H__
#define __HOST_HID_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

void     host_hid_init(void);
void     host_hid_task(void);
void host_hid_capture_begin(uint8_t device,uint8_t speed);
uint8_t host_hid_source_speed(void);
uint8_t host_hid_source_device(void);
uint32_t host_hid_source_generation(void);
void host_hid_capture_strings(uint8_t device,uint8_t ep0_size);
void     host_hid_get_identity(uint16_t *vid, uint16_t *pid);
uint8_t  host_hid_present(void);     /* bit0 键盘在线, bit1 鼠标在线 */

/**
 * @brief 官方主机栈拿到真设备的**设备描述符**（18 字节）后调用
 *
 * ★ 2026-10-15 审计补上的缺口：原来没有任何接口能填 `s_dev_desc`，
 *   于是 host_hid_get_device_desc() 恒返回 NULL，
 *   dev_hid_build_clone() 第一步就失败 → **克隆永远不可能成立**
 *   （而且失败路径是"干净回退"，所以从现象上看不出问题）。
 */
void host_hid_on_device_desc(const uint8_t *desc, uint16_t len);

/**
 * @brief 官方主机栈在枚举到 HID 设备时，把【报表描述符】交给本固件
 *
 * ★★ 这个回调必须接上。它是解析鼠标真实报表布局的唯一依据：
 *    游戏鼠标的 16 位位移 / Report ID / 非标准字段顺序都靠它识别。
 *    必须传入来源设备/接口；未知 Consumer/Vendor 描述符不得退回鼠标布局。
 */
void host_hid_on_report_desc(uint8_t device_index, uint8_t interface_index,
                             const uint8_t *desc, uint16_t len);

/** 按来源设备/接口分派，Consumer/Vendor 接口不能退回鼠标布局。 */
void host_hid_on_report(uint8_t device_index, uint8_t interface_index,
                        const uint8_t *report, uint16_t len);
void host_hid_on_packet(uint8_t device,uint8_t iface,uint8_t endpoint,const uint8_t *report,uint16_t len);
uint8_t host_hid_parse_config(uint8_t device,const uint8_t *data,uint16_t length);
uint8_t host_hid_device_class(uint8_t device_class, const uint8_t *config, uint16_t length);
uint8_t host_hid_capture_reports(uint8_t port, uint8_t device, uint8_t ep0_size);
void host_hid_poll_reset(void);
uint8_t host_hid_read_data(uint8_t usb_port,uint8_t device,uint8_t iface,uint8_t endpoint,uint8_t *data,uint16_t *length);
void host_hid_diag_enum(uint8_t device,uint8_t stage,uint8_t result);
void host_hid_poll_tick(void);
uint32_t host_hid_poll_period_us(uint8_t device,uint8_t iface,uint8_t ep);
uint8_t host_hid_poll_due(uint8_t device,uint8_t iface,uint8_t ep);
uint8_t host_hid_poll_blocked(uint8_t device,uint8_t iface,uint8_t ep);

/**
 * @brief 官方主机栈**每个轮询周期**调一次（不论这次有没有取到数据）
 *
 * 这是"透传兜底"的报活信号：真鼠标按住左键时若设备被拔掉、
 * 或者主机栈本身卡死/停止轮询，就不会再有任何回调 —— 那么
 * `g_real` 里"左键按住"会永久保持，被控机上就是**左键一直按住**。
 *
 * ★ 判据刻意不是"多久没收到报表"：HID 只在变化时报表，按住左键不动
 *   本来就可能几十秒没有任何报文，按静默判会误伤正常使用。
 *   所以用"主机栈还在不在轮询"来判断（见 app_cfg.h 的 REAL_HOST_SILENCE_GUARD_MS）。
 *
 * ★ 这是**整个主机栈**的报活（不区分键/鼠）：某一只设备被拔掉有它自己的
 *   掉线回调负责清状态；这个兜底只管"主机栈整体不动了"这一种情况。
 */
void host_hid_on_poll(void);

uint32_t host_hid_last_poll_ms(void);

/* ---- 描述符读取：供设备身份克隆使用 ----
 * 主机栈在枚举真设备时把这些描述符存下来，克隆时要用。
 * 没读到过就返回 NULL（克隆会因此被拒绝并回退，不会出事）。 */

/** 真设备的设备描述符（18 字节） */
const uint8_t *host_hid_get_device_desc(uint16_t *len);
/** 真设备的配置描述符（整块） */
const uint8_t *host_hid_get_config_desc(uint16_t *len);
/** 真设备的 HID 报表描述符；kind 1=鼠标 2=键盘 */
const uint8_t *host_hid_get_report_desc(uint8_t kind, uint16_t *len);

/* ============================================================================
 * 辅助（厂商）接口的报表描述符
 * ============================================================================
 * 厂商的配置软件会打开厂商接口，读取该接口的 HID 报表描述符。原来我们只留了
 * 鼠标/键盘两份，厂商接口来问就吃 STALL —— 那个接口在 Windows 里装不上，
 * 软件就"认不出设备"。这里把枚举时读到的**每个 HID 接口**的报表描述符都留一份。
 * ========================================================================== */

/** 官方主机栈取到某个接口的报表描述符后调用（iface_idx = HostCtl 里的接口顺序） */
void host_hid_on_report_desc_iface(uint8_t iface_idx, const uint8_t *desc, uint16_t len);

/** 取第 n 个辅助接口的报表描述符（n 从 0 开始） */
const uint8_t *host_hid_get_aux_report(uint8_t n, uint8_t *iface, uint16_t *len);

/** 捕获到的辅助接口个数 */
uint8_t host_hid_aux_report_count(void);

/* ============================================================================
 * MS OS 描述符（字符串 0xEE + 扩展兼容 ID）—— WinUSB 绑定用
 * ========================================================================== */

/** 标准字符串都取完之后调用（由厂商主机栈枚举流程里的补丁 11 调） */
void host_hid_on_done_strings(uint8_t ep0_size);

const uint8_t *host_hid_get_os_string(uint16_t *len);
const uint8_t *host_hid_get_os_compat(uint16_t *len);

/** 真设备的字符串描述符（按索引）；没取到返回 NULL */
const uint8_t *host_hid_get_string(uint8_t index, uint16_t *len);

/**
 * @brief 官方主机栈读到真设备的字符串描述符后调用
 * @param index 字符串索引（0 = 语言 ID 列表，务必先取它）
 *
 * 实现方式：在主机栈完成设备枚举后，对 iManufacturer/iProduct/iSerialNumber
 * 三个索引（以及索引 0）各发一次 GET_DESCRIPTOR(STRING, index)，
 * 把结果交给这个函数。取不到就跳过 —— 克隆会因此记录"字符串缺失"，
 * 但仍然成立（主机问到缺失索引时回空串，枚举不受影响）。
 */
void host_hid_on_string_desc(uint8_t index, const uint8_t *desc, uint16_t len);

/** 官方主机栈读到配置描述符后调用 */
void host_hid_on_config_desc(const uint8_t *desc, uint16_t len);

/** 官方主机栈完成 HID 设备枚举 / 检测到拔出处调用 */
void host_hid_on_device(uint8_t device_index, uint8_t online,
                        uint16_t vid, uint16_t pid);
void host_hid_forget_device(uint8_t device_index);
uint8_t host_hid_keyboard_payload_valid(uint8_t device,uint8_t iface,const uint8_t *report,uint16_t length);

#ifdef __cplusplus
}
#endif
#endif /* __HOST_HID_H__ */
