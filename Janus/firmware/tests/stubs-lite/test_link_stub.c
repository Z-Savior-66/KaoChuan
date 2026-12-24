/**
 * @file    test_link_stub.c
 * @brief   dispatch.c 单元测试的依赖桩（链路对象与发帧捕获见 link_capture_stub.h）
 *
 * 目的：让 dispatch.c 能在主机上跑，从而验证
 *   · 双协议（串口/网口）同帧格式、行为完全一致
 *   · 默认 ACK-free、按需 ACK、NAK 语义
 *   · 命令 → state 的映射（含 R1/R2 端到端）
 *   · 断连保护「只停注入、不停透传」——★ 架构契约
 *
 * 只桩**依赖**，不桩被测逻辑：proto.c / state.c / dispatch.c / link.c 都是真代码。
 * （safety.c 在这个二进制里是**桩**；真 safety.c 的行为由 tests/test_async_push.c 覆盖。）
 */

#include "link_capture_stub.h"

/* ---- 桩里的计数器（模式 / 清克隆 / 重连），供回归断言 ---- */
static uint8_t s_stub_clone_cleared;
static uint8_t s_stub_reconnect_calls;
static uint8_t s_stub_build_clone_calls;

/* ============================ dispatch/link 依赖的函数桩 ============================ */

static uint32_t stub_baud=UART_BAUD_DEFAULT,stub_saved_baud;
static unsigned stub_baud_calls;
static uint8_t stub_baud_ready[2]={1,1},stub_baud_source;
void link_serial_set_baud(uint32_t baud) { stub_baud=baud;stub_baud_calls++; }
uint32_t link_serial_get_baud(void){return stub_baud;}
uint8_t link_serial_tx_idle(uint8_t id) {
    stub_baud_source=id;
    return (id==LINK_UART2 || id==LINK_UART3)?stub_baud_ready[id-1]:1;
}
void stub_serial_reset(void){stub_baud=UART_BAUD_DEFAULT;stub_saved_baud=stub_baud_calls=0;stub_baud_ready[0]=stub_baud_ready[1]=1;stub_baud_source=0;}
void stub_serial_ready(uint8_t id,uint8_t ready){stub_baud_ready[id-1]=ready;}
uint32_t stub_serial_baud(void){return stub_baud;}
uint32_t stub_serial_saved_baud(void){return stub_saved_baud;}
unsigned stub_serial_calls(void){return stub_baud_calls;}
uint8_t stub_serial_source(void){return stub_baud_source;}
void dev_hid_kick_output(void){}
static uint8_t stub_ip[4]={192,168,7,2},stub_gw[4]={192,168,7,1},stub_mask[4]={255,255,255,0};
static uint16_t stub_port=17890u,stub_saved_port;
static unsigned stub_net_calls,stub_save_calls;
void stub_network_reset(void){
    const uint8_t ip[4]={192,168,7,2},gw[4]={192,168,7,1},mask[4]={255,255,255,0};
    memcpy(stub_ip,ip,4);memcpy(stub_gw,gw,4);memcpy(stub_mask,mask,4);
    stub_port=17890u;stub_saved_port=0;stub_net_calls=stub_save_calls=0;
}
unsigned stub_network_calls(void){return stub_net_calls;}
unsigned stub_network_saves(void){return stub_save_calls;}
uint16_t stub_network_saved_port(void){return stub_saved_port;}

void link_eth_reconfigure(const uint8_t ip[4], const uint8_t gw[4],
                          const uint8_t mask[4], uint16_t port)
{
    memcpy(stub_ip,ip,4);memcpy(stub_gw,gw,4);memcpy(stub_mask,mask,4);stub_port=port;++stub_net_calls;
}

void link_eth_get_config(uint8_t ip[4], uint8_t gw[4], uint8_t mask[4], uint16_t *port)
{
    memcpy(ip,stub_ip,4);memcpy(gw,stub_gw,4);memcpy(mask,stub_mask,4);*port=stub_port;
}

void link_eth_set_port_probe(void) { }
uint8_t link_eth_is_linked(void) { return 1u; }

void     dev_hid_set_rate(uint8_t rate) { (void)rate; }
/* dispatch_task() 现在会按 ident_mode 调它（CMD_SET_IDENTITY 真的要建克隆） */
uint8_t  dev_hid_build_clone(void) { s_stub_build_clone_calls++; return 1u; }
uint8_t  stub_build_clone_result(void) { return 1u; }
uint8_t  dev_hid_clone_active(void) { return 0u; }
const uint8_t *dev_hid_dev_desc(void) { return 0; }
const uint8_t *dev_hid_cfg_desc(uint16_t *len) { if (len) { *len = 0u; } return 0; }
const uint8_t *dev_hid_hid_desc(uint8_t kind, uint16_t *len) { (void)kind; if (len) { *len = 0u; } return 0; }
const uint8_t *dev_hid_report_desc(uint8_t kind, uint16_t *len) { (void)kind; if (len) { *len = 0u; } return 0; }
const uint8_t *dev_hid_string_desc(uint8_t index, uint16_t *len) { (void)index; if (len) { *len = 0u; } return 0; }
uint16_t dev_hid_interval_of(uint8_t rate) { return (uint16_t)rate; }
void     dev_hid_set_identity(uint16_t vid, uint16_t pid) { (void)vid; (void)pid; }
void     dev_hid_soft_reconnect(void) { s_stub_reconnect_calls++; }
uint8_t  dev_hid_is_enumerated(void) { return 1u; }

void host_hid_get_identity(uint16_t *vid, uint16_t *pid) { *vid = 0xAAAA; *pid = 0xBBBB; }
void dev_hid_get_identity(uint16_t *vid, uint16_t *pid) { *vid = DEF_USB_VID; *pid = DEF_USB_PID; }

void cfg_store_save(void)  { ++stub_save_calls;stub_saved_port=stub_port;stub_saved_baud=stub_baud; }
void cfg_store_reset(void) { }
void cfg_store_apply(void) { }

void safety_clear_fault(void) { }
void safety_reboot(void)      { }
void safety_set_fault(uint8_t c) { (void)c; }
/* ---- 工作模式（性能/透传）：桩 + 调用计数 ----
 * 计数用于验证"同一个值再发一次不会重复设"（否则会白重建克隆 + 白重连一次）。 */
static uint8_t s_stub_mode = MODE_DEFAULT;
static uint8_t s_stub_mode_calls;

void    dev_hid_set_mode(uint8_t mode) { s_stub_mode = mode; s_stub_mode_calls++; }
uint8_t dev_hid_get_mode(void) { return s_stub_mode; }
uint8_t dev_hid_gamepad_layout(void){return s_stub_mode==MODE_GAMEPAD?1:0;}
uint8_t stub_mode_set_calls(void) { return s_stub_mode_calls; }
void    stub_mode_reset(void) { s_stub_mode = MODE_DEFAULT; s_stub_mode_calls = 0u; s_stub_clone_cleared = 0u; s_stub_reconnect_calls = 0u; }
uint8_t dev_hid_get_effective_interval(void) { return HID_INTERVAL_8K; }

void    dev_hid_update_rate(void) { s_stub_mode_calls += 0u; }   /* 桩：不需要真动作 */

/* 清克隆：桩里只需存在（真实实现会重设描述符/端点/节奏） */
void    dev_hid_clear_clone(void) { s_stub_clone_cleared++; }
uint8_t stub_reconnect_calls(void) { return s_stub_reconnect_calls; }
uint8_t stub_build_clone_calls(void) { return s_stub_build_clone_calls; }
void    stub_build_clone_reset(void) { s_stub_build_clone_calls = 0u; }
void    stub_reconnect_reset(void) { s_stub_reconnect_calls = 0u; }
uint8_t stub_clone_cleared(void) { return s_stub_clone_cleared; }

/* 可设置：让 dispatch_fill_stats 的"故障码透传"能被端到端验证 */
static uint8_t s_stub_fault;
void    stub_set_fault(uint8_t code) { s_stub_fault = code; }
uint8_t safety_in_fault(void) { return s_stub_fault; }
void safety_init(void) { }
void safety_feed_watchdog(void) { }

void     safety_stat_inc_hid_tick(void)        { }
void     safety_stat_inc_inj_sent(uint32_t n)  { (void)n; }
void     safety_stat_inc_real_sent(uint32_t n) { (void)n; }
void     safety_stat_inc_kbd_sent(uint32_t n)  { (void)n; }
uint32_t safety_stat_hid_ticks(void) { return 0u; }
uint32_t safety_stat_inj_sent(void)  { return 0u; }
uint32_t safety_stat_real_sent(void) { return 0u; }
uint32_t safety_stat_kbd_sent(void)  { return 0u; }
uint8_t  safety_reports_changed(void) { return 0u; }

uint8_t dispatch_inject_allowed(void);
uint16_t dispatch_inject_timeout(void);
uint8_t dispatch_sub_async(void);

/* 供测试直接读内部状态 */
uint8_t  test_inject_allowed(void) { return dispatch_inject_allowed(); }
uint16_t test_inject_timeout(void) { return dispatch_inject_timeout(); }
uint8_t  test_sub_async(void)      { return dispatch_sub_async(); }

#include "gamepad.h"
static uint8_t mock_gp_config[GP_CONFIG_BYTES];
uint8_t dev_hid_gamepad_set(const uint8_t *c,uint16_t n){return gp_decode(c,n,mock_gp_config);}
void dev_hid_gamepad_get(uint8_t c[GP_CONFIG_BYTES]){if(!mock_gp_config[0])gp_defaults(mock_gp_config);memcpy(c,mock_gp_config,GP_CONFIG_BYTES);}
uint8_t dev_hid_gamepad_response_set(const uint8_t *p,uint16_t n){return n==GP_RESPONSE_BYTES && gp_response_set(mock_gp_config,1,p);}

uint8_t dev_hid_gamepad_delay_set(const uint8_t *p,uint16_t n){if(n!=2u||proto_get_u16(p)>5000u)return 0;if(!mock_gp_config[0])gp_defaults(mock_gp_config);for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)memcpy(mock_gp_config+GP_SWAP_DELAY+2*i,p,2);return 1;}
uint8_t dev_hid_gamepad_controls_set(const uint8_t *p,uint16_t n){if(n!=GP_CONTROLS_BYTES||!gp_controls_valid(p))return 0;if(!mock_gp_config[0])gp_defaults(mock_gp_config);memcpy(mock_gp_config+GP_CONTROLS,p,n);return 1;}
uint8_t dev_hid_gamepad_delays_set(const uint8_t *p,uint16_t n){if(n!=GP_SWAP_DELAY_BYTES||!gp_switch_delays_valid(p))return 0;if(!mock_gp_config[0])gp_defaults(mock_gp_config);memcpy(mock_gp_config+GP_SWAP_DELAY,p,n);return 1;}
uint8_t dev_hid_gamepad_inputs_set(const uint8_t *p,uint16_t n){if(n!=GP_INPUT_EXTENSION_BYTES || !gp_input_extension_valid(p))return 0;if(!mock_gp_config[0])gp_defaults(mock_gp_config);memcpy(mock_gp_config+GP_SWITCH_INPUTS,p,n);return 1;}
