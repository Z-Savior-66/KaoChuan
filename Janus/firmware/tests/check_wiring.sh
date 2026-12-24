#!/bin/sh
# ============================================================================
# ★★ 接线审计（文本级）—— "函数写了但没人调"必须失败，而不是静默沉默
#
# 为什么需要它（2026-10-15 审计）：
#   这批代码里最严重的缺陷**全都不是逻辑错**，而是"接线没接"：
#     · link_init_all() 先拷贝后 init    → 网口全死、回读全死、日志全丢（1022 断言全绿）
#     · host_hid_on_device_desc/on_report/on_report_desc/on_device 零调用者
#                                        → 透传真键鼠没有数据来源、克隆也没有来源
#     · dev_hid_build_clone() 零调用者    → "设备身份克隆"功能整体不生效
#     · dev_hid_*_desc() 零调用者         → 被控机永远拿到自带描述符
#     · 主机侧 FERRUM/CAT/PNA 有而 JANUS 没有的那些白名单，同理
#   编译器、单元测试、静态分析、交叉编译**都查不出这类问题** ——
#   因为每一半各自都是对的。所以专门加这一道文本审计。
#
# 判据：把"提到符号"的行按 C 语法粗筛一遍 ——
#   · 先剥掉 // 与 /* */ 注释（**把调用注释掉也算没接线**）
#   · 再排掉声明/定义行（以类型名开头的那种）
# 剩下的就是真实接线点数，小于期望值即失败。
#
# 用法:  sh tests/check_wiring.sh
# ============================================================================
cd "$(dirname "$0")/.." || exit 1

python3 - <<'PY'
import io, os, re, sys

FAIL, OK = [], []

import re as _re2
def _strip_comments(t):
    t = _re2.sub(r'/\*.*?\*/', '', t, flags=_re2.S)
    return '\n'.join(l.split('//')[0] for l in t.split('\n'))

def _func_body(text, name):
    """按花括号配对取函数体。
    ★ 必须配对取，不能用"固定窗口"——窗口会把后面函数的写法也算进来，
      于是"把临界区去掉"照样绿（这个假绿踩过两次）。"""
    m = _re2.search(r'\b' + _re2.escape(name) + r'\s*\([^)]*\)\s*\{', text)
    if not m:
        return ''
    i = m.end() - 1
    depth = 0
    for j in range(i, len(text)):
        if text[j] == '{':
            depth += 1
        elif text[j] == '}':
            depth -= 1
            if depth == 0:
                return text[i:j + 1]
    return text[i:]


# 一行里出现 sym 且**不是**"注释/声明/定义"才算一处接线
DECL_RE = re.compile(
    r'^\s*(static\s+)?(const\s+)?'
    r'(void|uint8_t|uint16_t|uint32_t|int|unsigned|Status|bool|struct)\b[^;=]*$')

def strip_comments(text):
    """去掉 /* */ 与 // 注释，保留行结构。"""
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    out = []
    for line in text.split('\n'):
        i = line.find('//')
        out.append(line if i < 0 else line[:i])
    return out

def count_calls(path, sym):
    if not os.path.isfile(path):
        return None
    n = 0
    for line in strip_comments(io.open(path, encoding='utf-8', errors='ignore').read()):
        if sym not in line:
            continue
        if DECL_RE.match(line):
            continue
        n += 1
    return n

def need(path, sym, minimum, desc):
    n = count_calls(path, sym)
    name = os.path.basename(path)
    if n is None:
        FAIL.append("  \033[31mFAIL\033[0m %-26s 文件不存在（%s）" % (name, desc))
        return
    if n < minimum:
        FAIL.append("  \033[31mFAIL\033[0m %-26s %-30s 接线点 %d < %d —— %s"
                    % (name, sym, n, minimum, desc))
    else:
        OK.append("  \033[32mOK\033[0m   %-26s %-30s %d 处" % (name, sym, n))

def forbid(path, pattern, desc):
    name = os.path.basename(path)
    if os.path.isfile(path):
        for line in strip_comments(io.open(path, encoding='utf-8', errors='ignore').read()):
            if re.search(pattern, line):
                FAIL.append("  \033[31mFAIL\033[0m %-26s %s（仍出现在：%s）"
                            % (name, desc, line.strip()[:70]))
                return
    OK.append("  \033[32mOK\033[0m   %-26s %s" % (name, desc))

def flush():
    global OK
    print('\n'.join(OK))
    OK = []

print("=== A. 固件：中断 / 主循环 / 描述符的接线 ===")

V = 'tests/vendor/usb'

import re as _re2
def _strip_comments(t):
    t = _re2.sub(r'/\*.*?\*/', '', t, flags=_re2.S)
    return '\n'.join(l.split('//')[0] for l in t.split('\n'))
if os.path.isdir(V):
    # USB 主机栈 → 固件：真键鼠透传与克隆的数据来源（prepare_vendor.sh 补丁 7）
    need(V + '/app_km.c', 'host_hid_on_report',      1, '透传数据入口（真键鼠报表）')
    need(V + '/app_km.c', 'host_hid_on_report_desc', 1, '鼠标布局解析的依据')
    need(V + '/app_km.c', 'host_hid_on_config_desc', 1, '克隆用的配置描述符来源')
    need(V + '/app_km.c', 'host_hid_on_device_desc', 1, '克隆用的设备描述符来源')
    need(V + '/app_km.c', 'host_hid_on_device',      1, '在线/掉线状态（掉线要释放真实持续态）')
    need(V + '/app_km.c', 'host_hid_on_poll',        1, '主机栈轮询报活（透传兜底的武装信号）')
    need(V + '/app_km.c', 'host_hid_on_string_desc', 6, '克隆的字符串层（厂商/产品/序列号，两条枚举路径）')
    # 设备栈 → 固件：描述符 getter（"克隆有没有效果"就取决于这几行）
    need(V + '/ch32v407_usbhs_device.c', 'dev_hid_dev_desc',    1, '设备描述符走 getter')
    need(V + '/ch32v407_usbhs_device.c', 'dev_hid_cfg_desc',    2, '配置描述符走 getter（含远端唤醒判定）')
    need(V + '/ch32v407_usbhs_device.c', 'dev_hid_hid_desc_for_iface',    1, 'HID 描述符按接口号取（不写死偏移）')
    need(V + '/ch32v407_usbhs_device.c', 'dev_hid_report_desc_for_iface', 1, '报表描述符按接口号取')
    # ★ 反例：按协议猜的旧写法不许再出现（克隆后接口编号来自真设备）
    if 'dev_hid_hid_desc(2u' in io.open(V + '/ch32v407_usbhs_device.c', encoding='utf-8', errors='ignore').read():
        FAIL.append("  \033[31mFAIL\033[0m %-26s 仍在按协议猜接口（dev_hid_hid_desc(kind, ...)）"
                    % 'ch32v407_usbhs_device.c')
    need(V + '/ch32v407_usbhs_device.c', 'dev_hid_report_desc', 1, '报表描述符走 getter（经 for_iface）')
    need(V + '/ch32v407_usbhs_device.c', 'dev_hid_string_desc', 4, '字符串描述符走 getter')
    forbid(V + '/ch32v407_usbhs_device.c', r'MyCfgDescr\[(18|43)\]',
           '不再有硬编码描述符偏移')
    forbid(V + '/usb_host_config.h', r'DEF_DEBUG_PRINTF\s+1',
           '官方 printf 调试输出已关（否则第一次枚举就会卡死）')
else:
    OK.append("  (跳过 vendor 接线检查：tests/vendor 未生成 —— 先跑 check_syntax.sh)")
flush()

# 固件内部：中断里只置标志，主循环把事做完
need('User/main.c',     'dispatch_task',         1, '主循环执行被推迟的重活/异步上报')
need('User/main.c',     'report_guard_trips',    1, '把固件侧兜底释放报给上位机')
need('User/dispatch.c', 'dev_hid_build_clone',   1, 'CMD_SET_IDENTITY 真的要建克隆')
need('User/dispatch.c', 'state_inj_note_cmd',    1, '每条命令重置卡键保护计时')
need('User/dev_hid.c',  'state_inj_return_move', 1, '端点忙时把位移放回队列（不许丢）')
need('User/dev_hid.c',  'dispatch_request_async_buttons', 1, 'TIM5 中断里只置标志')
need('User/safety.c',   'link_broadcast',        2, '推送 ASYNC_BUTTON / ASYNC_KEY')
# USB 主机栈必须真的跑起来（否则透传/克隆都没有数据来源）
need('User/host_hid.c', 'USBH_MainDeal',         1, '主机栈主任务（设备插拔/枚举/端点轮询）')
# ★ 厂商主机栈的时序全靠 Delay_Ms/Delay_Us，而它们依赖 Delay_Init() 算出来的常数。
#   没这一句 → p_ms = 0 → SysTick 等到天荒地老 → 卡死在枚举里 → 看门狗复位 → 上电就重启。
#   这一条**编译器不报、测试也测不到**，只有把厂商栈和 debug.c 放在一起读才发现。
need('User/host_hid.c', 'Delay_Init',            1, '厂商主机栈的延时依赖（漏了会卡死枚举）')
# ★ 让厂商驱动能认出设备的两个接线（缺任一条 → 厂商接口"没反应"、驱动超时）
#   调用点在**厂商副本**里（我们只提供函数），所以分开盯：
need(V + '/app_km.c', 'host_hid_on_report_desc_iface', 1,
     '枚举时把厂商接口的报表描述符也留一份')
need(V + '/ch32v407_usbhs_device.c', 'dev_hid_arm_endpoints', 1,
     '总线复位后把克隆的端点补回去')
need('User/dev_hid.c', 'dev_hid_arm_endpoints', 2,
     '设备初始化与软重连之后都要重新配端点')
# ★ MS OS 描述符（WinUSB 绑定）：抓一份 → 存进克隆 → 设备侧原样答出去
need(V + '/app_km.c', 'host_hid_on_done_strings', 1,
     '枚举收尾时抓 0xEE 串与扩展兼容 ID（厂商软件走 WinUSB 时必需）')
need('User/host_hid.c', 'USBH_GetOsStrDescr', 1, '取 0xEE 串（工具由厂商副本提供）')
# ★ 键鼠各自都是复合设备时，描述符必须**按设备分开存**并优先鼠标：
#   混着用会拿到"鼠标的 VID/PID + 键盘的配置描述符" → 配置里没有鼠标接口 → 克隆被拒
need('User/host_hid.c', 's_cur_is_source', 6, '辅助报表只从克隆模板那台设备上抓（实测 6 处）')
# ★ 纯鼠标模板要补键盘接口，否则描述符里没有键盘接口 → 被控机不轮询 EP1 →
#   真键盘透传与键盘注入**双双失声**
need('User/dev_hid.c', 'clone_add_keyboard_iface', 1, '模板无键盘接口时补一个我们自己的')
# ★ 未处理的类请求必须 STALL：原来 GET_REPORT 落到 default → errflag 保持 0 →
#   通用 Tx 分支把 EP0 缓冲里的**残留字节**当响应发出去（回垃圾而不是 STALL）
need(V + '/ch32v407_usbhs_device.c', 'HID_GET_REPORT', 1, 'GET_REPORT 明确 STALL（别回残留垃圾）')
# ★ 工作模式：命令进得来、模式确实落到 dev_hid、延迟重活真的会被执行
need('User/dispatch.c', 'CMD_SET_MODE',        1, '模式命令接进命令表')
need('User/dispatch.c', 'DEFER_MODE',          3, '延迟位定义 / 置位 / 主循环处理')
need('User/dispatch.c', 'dev_hid_update_rate', 1, '换模式后把新节奏落到 TIM5')
# ★ 本批新命令：命令表登记 + 处理函数存在（少一个就是"发了没人处理"）
for cmd in ['CMD_MOUSE_RAW_FRAME', 'CMD_CLICK_SCHED', 'CMD_TURBO', 'CMD_SILENT_CLICK',
            'CMD_KEY_MULTI', 'CMD_GET_BUTTON_SRC', 'CMD_QUERY_KEY', 'CMD_GET_REJECTS']:
    need('User/dispatch.c', cmd, 1, '命令表登记')
# ★ 自愈：检查函数定义 + host_hid_task 调用 + 头文件暴露
need('User/host_hid.c', 'host_hid_check_heal', 2, '自愈检查实现 + 主任务里调用')
need('User/host_hid.h', 'host_hid_check_heal', 1, '自愈 API 暴露给诊断')
# ★★ 输出端点**不许写死 EP1/EP2**：透传模式端点保真时，真鼠标可能是 EP3，
#    写死就会把报表发到没人取的地方（现象：鼠标完全不动）
if 'ep_send(1u' in io.open('User/dev_hid.c', encoding='utf-8', errors='ignore').read():
    FAIL.append("  \033[31mFAIL\033[0m %-26s dev_hid_emit 仍写死 EP1（透传模式会发错端点）" % 'dev_hid.c')
if 'ep_send(2u' in io.open('User/dev_hid.c', encoding='utf-8', errors='ignore').read():
    FAIL.append("  \033[31mFAIL\033[0m %-26s dev_hid_emit 仍写死 EP2（透传模式会发错端点）" % 'dev_hid.c')
need('User/dev_hid.c', 's_mouse_ep', 4, '生效端点号：发布 + 使用 + 两处回退')
# ★★ "关闭克隆"必须真的清掉克隆状态：只在 IDENT_LOCAL 分支发事件的写法
#    会让设备身份仍然来自真设备（点了关闭、界面成功、游戏机毫无变化）
need('User/dev_hid.c',  'clone cleared', 1, '清克隆时留一条日志（定义行会被计数器跳过）')
need('User/dispatch.c', 'dev_hid_clear_clone', 1, 'IDENT_LOCAL 分支必须真的清克隆')
# ★ 建克隆的两条出口都要把节奏落到 TIM5（否则切模型后注入延迟静默退化）
need('User/dev_hid.c', 'dev_hid_update_rate', 3, '建克隆成功/失败两条出口 + 对外接口')
# ★ 三态查询必须报"物理真相"，不许被屏蔽表过滤掉
if 'g_mask.kbd_keymap[hid_key >> 3]' in io.open('User/state.c', encoding='utf-8', errors='ignore').read():
    FAIL.append("  \033[31mFAIL\033[0m %-26s 三态查询又被屏蔽表过滤了（应报物理态）" % 'state.c')
# ★ 卡键保护必须排除"固件自己在管"的按键（点击/调度/连发/静默点击）
if 'btn_self_managed' not in io.open('User/state.c', encoding='utf-8', errors='ignore').read():
    FAIL.append("  \033[31mFAIL\033[0m %-26s 卡键保护没有排除固件自管的按键（长按调度会被提前松开）" % 'state.c')
# ★ 停火必须把新增的自动化也清掉（否则停火后按键/位移自己复活）
_st = io.open('User/state.c', encoding='utf-8', errors='ignore').read()
if 'g_inj.has_sched = 0u;' not in _st.split('void state_inj_panic')[1][:2000]:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 停火没有清掉连点调度（停火后会自己按回去）" % 'state.c')
if 'g_inj.turbo_btn = 0u;' not in _st.split('void state_inj_panic')[1][:2000]:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 停火没有清掉连发" % 'state.c')
if 'g_inj.silent_phase = 0u;' not in _st.split('void state_inj_panic')[1][:2000]:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 停火没有清掉静默点击（会凭空反向移动）" % 'state.c')
# ★ 接收侧：单次 feed 最多 8 帧，调用方必须按"实际消费字节数"推进游标，
#   并且主循环必须每轮榨干剩余帧 —— 否则一次下发很多命令时后面的会卡住/被丢
_dp2 = io.open('User/dispatch.c', encoding='utf-8', errors='ignore').read()
# ★ 设置类命令必须"要回执"：否则老固件静默忽略新命令，上位机以为设置生效了
_drv = io.open('../Apotheosis/mouse/janus_driver.cpp', encoding='utf-8', errors='ignore').read()
_drv_code = _strip_comments(_drv)
if 'sendSettingWithAck' not in _drv_code:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 设置类命令没有回执校验（老固件会静默忽略）" % 'janus_driver.cpp')
if _drv_code.count('sendSettingWithAck(janus::cmd::') < 3:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 只有部分设置命令走了回执校验" % 'janus_driver.cpp')
# ★★ WCHNET 的 socket API 只许在 link_eth.c 的主循环路径里调用
#    （协议栈不可重入；官方允许的只有 TIM2 里的 WCHNET_TimeIsr）
for _f in ('User/dispatch.c', 'User/dev_hid.c', 'User/link.c', 'User/state.c'):
    _t = _strip_comments(io.open(_f, encoding='utf-8', errors='ignore').read())
    if 'WCHNET_' in _t:
        FAIL.append("  \033[31mFAIL\033[0m %-26s 在 %s 里调了 WCHNET（协议栈不可重入，只能在 link_eth 主循环）" % (_f.split('/')[-1], _f))
# ★ 复合更新必须进临界区（判据写在 crit.h 里）：state_set_rate / state_set_smooth
_st2 = _strip_comments(io.open('User/state.c', encoding='utf-8', errors='ignore').read())
for _fn2 in ('state_set_rate', 'state_set_smooth'):
    # ★ 必须**按花括号配对取函数体**：固定窗口会把后面那个函数的 crit_enter 也算进来
    #   （踩过：去掉临界区后审计照样绿）
    _body2 = _func_body(_st2, _fn2)
    if 'crit_enter' not in _body2:
        FAIL.append("  \033[31mFAIL\033[0m %-26s %s 是复合更新却没有临界区" % ('state.c', _fn2))
# ★★ "生产者有两个上下文"的共享结构必须成对提交（先填后发布 / 临界区里提交）：
#   ① 端点清单：发布 = memcpy + count 同一临界区；消费 = 临界区里取整份快照
_dh = _strip_comments(io.open('User/dev_hid.c', encoding='utf-8', errors='ignore').read())
if 'memcpy(s_arm, tmp, (size_t)n * sizeof(tmp[0]));\n        s_arm_count = n;' not in _dh:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 端点清单不是「复制+计数」一起发布（中断会看到半新清单）" % 'dev_hid.c')
if 'n = s_arm_count;\n    if (n > 8u) { n = 8u; }\n    if (n != 0u) { memcpy(snap, s_arm' not in _dh:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 端点清单消费端没有在临界区里取快照" % 'dev_hid.c')
#   ② 异步事件队列：写条目 + 推进 head 同一临界区
if 's_async_q_head = next;\n        crit_exit(cs);' not in _strip_comments(_dp2):
    FAIL.append("  \033[31mFAIL\033[0m %-26s 异步事件队列的入队不是原子的（会丢事件/参数串台）" % 'dispatch.c')
#   ③ 延迟重活的载荷（u32 波特率）：写与读都要在同一临界区里
if 'baud = s_defer_baud;' not in _strip_comments(_dp2):
    FAIL.append("  \033[31mFAIL\033[0m %-26s 延迟载荷没有在临界区里读取（撕裂读会配出垃圾波特率）" % 'dispatch.c')
# ★ 发送环必须"一次性发布 head"：生产者有两个上下文（串口中断 + 主循环），
#   裸读改写会让消费者发出半帧、或从没写过的槽里取字节（报文损坏）
_ls2 = _strip_comments(io.open('User/link_serial.c', encoding='utf-8', errors='ignore').read())
if 'c = crit_enter();\n    p->tx_head = head;' not in _ls2:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 发送环没有一次性发布 head（会发出半帧/损坏报文）" % 'link_serial.c')
if 'head = p->tx_head;\n    tail = p->tx_tail;' not in _ls2:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 发送环在临界区外读 tail（撕裂读会算错空间）" % 'link_serial.c')
# ★ 轴向编号必须向后兼容：2..5 仍是 X+/X-/Y+/Y-，滚轮只能用 8/9/10
_dp_ax = _strip_comments(_dp2)
if 'else if (axis <= 5u)' not in _dp_ax or 'axis == 8u' not in _dp_ax:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 轴向编号被重排（旧上位机的 axis=2 会被当成滚轮）" % 'dispatch.c')
_pj = io.open('../Apotheosis/mouse/janus/janus_proto.h', encoding='utf-8', errors='ignore').read()
if 'WheelWhole = 8' not in _pj or 'XPlus = 2' not in _pj:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 上位机 MaskAxis 与固件的向后兼容编号不一致" % 'janus_proto.h')
# ★ 报表长度必须覆盖"整段"（含填充/厂商字段）：只按认得字段的末端算会发短报表，
#   被控机的 HID 栈按声明长度收帧 → 整包丢弃（现象：鼠标完全不动，极难查）
_hrm = io.open('User/hid_report_map.c', encoding='utf-8', errors='ignore').read()
if 'map->report_bits != 0u && (uint16_t)map->report_bits > bits' not in _hrm:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 报表长度没和整段位长取最大值（会发短报表）" % 'hid_report_map.c')
# ★ 身份回报必须按"实际呈现"判（克隆真的生效了吗），不能按配置意图
if 'if (dev_hid_clone_active())' not in _strip_comments(_dp2):
    FAIL.append("  \033[31mFAIL\033[0m %-26s 身份回报按配置意图判（克隆建失败时会谎报）" % 'dispatch.c')
# ★ 断连保护超时只能有一份存储（两份 = 存档/回读/闸门三处静默不一致）
_dp4 = _strip_comments(_dp2)
if 's_inject_timeout_ms' in _dp4:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 断连保护超时又出现了第二份存储（存档与闸门会不一致）" % 'dispatch.c')
if 'g_cfg.inject_timeout_ms = ms;' not in _dp4:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 设置超时没有写进唯一真源 g_cfg" % 'dispatch.c')
# ★★ 中断里不许 vsnprintf：串口中断可达的命令处理器不得出现 link_log
#    （handle_frame 在 UART 中断里跑；link_log 会走 vsnprintf，会整段推迟 8K 节拍）
_dp3 = _strip_comments(_dp2)

for _fn in ('cmd_set_mode', 'cmd_set_smooth', 'cmd_set_timeout', 'cmd_set_kbd_hold'):
    _body = _func_body(_dp3, _fn)
    if 'link_log' in _body:
        FAIL.append("  \033[31mFAIL\033[0m %-26s %s 在中断里打日志（vsnprintf 会推迟 8K 节拍）" % ('dispatch.c', _fn))
if 'report_config_changes' not in _dp3:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 没有主循环的配置变化观测（中断里的日志没处去）" % 'dispatch.c')
# ★ 停火不许清故障码（会顺手抹掉硬件/自检故障，红灯与故障码一起说谎）
#   ★ 判据必须**先去注释**：注释里提到旧写法不算违规（这里踩过一次假红）
if 'safety_clear_fault(' in _strip_comments(_dp2):
    FAIL.append("  \033[31mFAIL\033[0m %-26s 停火路径又在清故障码（硬件故障会被抹掉）" % 'dispatch.c')
# ★ 异常上下文不许调 vsnprintf：NMI/HardFault 只能用 quiet 版
_it = io.open('User/ch32v4x7_it.c', encoding='utf-8', errors='ignore').read()
_it_code = _strip_comments(_it)
if 'safety_set_fault(' in _it_code:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 异常上下文里用了会打印的置故障（HardFault 里 vsnprintf 会二次异常）" % 'ch32v4x7_it.c')
if 'safety_set_fault_quiet(' not in _it_code or 'NVIC_SystemReset()' not in _it_code:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 异常上下文缺少安静置故障或软复位" % 'ch32v4x7_it.c')
# ★ ETH 对端必须是"最近 N 个"而不是"最后一个"：
#   否则某个诊断工具说一句话，异步推送就全部改道，上位机静默失聪
_le = io.open('User/link_eth.c', encoding='utf-8', errors='ignore').read()
if 'peer_remember' not in _le or 's_peers[i].used == 0u' not in _le:
    FAIL.append("  \033[31mFAIL\033[0m %-26s ETH 只记最后一个对端（推送会被工具抢走）" % 'link_eth.c')
if 'peer_clear()' not in _le:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 断链后没有清对端表（会往失效地址发）" % 'link_eth.c')
# ★ 异步事件队列：深度必须够一次插拔突发（≥16），满了必须记账（不许静默丢）
if '#define ASYNC_Q_MAX     16u' not in _dp2:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 异步事件队列深度不足（一次突发会丢事件）" % 'dispatch.c')
if 's_async_q_drop++' not in _dp2:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 队列满时静默丢事件（没有记账）" % 'dispatch.c')
if 'report_drops()' not in _dp2:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 丢事件/丢帧没有上报路径" % 'dispatch.c')
if 'proto_rx_free(&l->rx)' not in _dp2:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 分片没有按解析缓冲剩余空间约束（会静默丢头）" % 'dispatch.c')
if 'dispatch_drain_inputs' not in _dp2 or 'dispatch_drain_inputs();' not in _dp2:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 主循环没有榨干剩余帧（第 9 条之后会卡住）" % 'dispatch.c')
_ls = io.open('User/link_serial.c', encoding='utf-8', errors='ignore').read()
if 'used = dispatch_feed' not in _ls:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 串口没有按实际消费推进 rx_last（会丢命令）" % 'link_serial.c')
# ★ ETH 发送必须核对实际发出的长度（只判返回值会把"发了一半"当成功）
if '(u32)m == len' not in _le and '(u32)n == len' not in _le:
    FAIL.append("  \033[31mFAIL\033[0m %-26s ETH 没有核对部分发送（截断的帧会被当成功）" % 'link_eth.c')
# ★ 克隆模板重新枚举时要清辅助报表池（否则残留上一台设备的描述符）
_hh = io.open('User/host_hid.c', encoding='utf-8', errors='ignore').read()
if 's_aux_rpt_count = 0u;\n        memset(s_aux_rpt_len' not in _hh:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 模板重新枚举时没清辅助报表池（会残留旧设备描述符）" % 'host_hid.c')
# ★ 订阅时必须把"当前故障态/克隆状态"也推一次（否则新连上的上位机
#   一直显示上一次会话缓存下来的旧故障码）
_dp = io.open('User/dispatch.c', encoding='utf-8', errors='ignore').read()
if 'dispatch_request_async_event(EVT_FAULT, safety_in_fault())' not in _dp:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 订阅时没有推当前故障态（上位机会显示旧故障码）" % 'dispatch.c')
# ★ 工作模式必须被持久化（否则掉电后板子回到性能模式、而上位机写着透传，
#   两边不一致且没有任何提示）
_cfg = io.open('User/cfg_store.c', encoding='utf-8', errors='ignore').read()
if 'dev_hid_get_mode()' not in _cfg:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 工作模式没有存进 Flash（掉电会回到默认）" % 'cfg_store.c')
if 'dev_hid_set_mode(' not in _cfg:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 上电没有恢复工作模式" % 'cfg_store.c')
if 'dev_hid_clear_clone' not in _cfg:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 配置为本地身份时没清克隆（恢复默认也关不掉伪装）" % 'cfg_store.c')
if '_Static_assert(sizeof(cfg_blob_t) == 42u' not in _cfg:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 配置结构体布局没有钉住（改动会让旧配置失效）" % 'cfg_store.c')
# ★ 端点描述符 bLength != 7 必须拒绝（静默跳过会转发未重映射的端点）
_hc = io.open('User/hid_clone.c', encoding='utf-8', errors='ignore').read()
if 'btype == DT_ENDPOINT && blen < 7u' not in _hc:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 端点描述符长度非法时会静默跳过（会转发未重映射的端点）" % 'hid_clone.c')
# ★ 多键"点按"必须由固件定时松开（原来只按下、要等 2 秒卡键保护兜底）
if 'keys_remove(g_inj.kbd_keys, g_inj.multi_keys[k])' not in _st:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 多键点按没有定时松开（键会一直按着）" % 'state.c')
# ★ 绝对态命令不许覆盖固件自管的按键位
if 'inj_managed_btn_mask' not in _st:
    FAIL.append("  \033[31mFAIL\033[0m %-26s 绝对态命令会覆盖固件自管的按键位" % 'state.c')
# ★ 连发关闭必须松开按键
if 'g_inj.btn_mask & (uint8_t)~g_inj.turbo_btn' not in io.open('User/state.c', encoding='utf-8', errors='ignore').read():
    FAIL.append("  \033[31mFAIL\033[0m %-26s 关连发时没有松开按键（会永久卡键）" % 'state.c')
# ★ 新增配置键 janus_mode 的"六处对齐"必须一处不缺（少一处 = 界面能改、跑起来没变）
need('../Apotheosis/config/config.h',      'janus_mode', 1, '配置键 schema')
need('../Apotheosis/config/config.cpp',    'janus_mode', 3, '默认值 + 读入夹取 + 写回带注释')
need('../qt_ui/config/ConfigManager.cpp',  'janus_mode',  2, 'getter/setter 用的键名（Hardware/janus_mode）')
need('../qt_ui/config/config_bridge.cpp',  'janus_mode', 2, '两个方向的桥接')
need('../qt_ui/pages/HardwarePage.cpp',    'janusWorkMode', 5, '界面控件 + 载入 + 回写')
need('../Apotheosis/mouse/janus_driver.cpp', 'setMode',   2, '下发命令')
need('User/host_hid.c', 'USBH_GetOsVendorRequest', 1, '发厂商控制传输要扩展兼容 ID')
need(V + '/ch32v407_usbhs_device.c', 'dev_hid_os_string_desc', 1, '0xEE 串的原样转发')
need(V + '/ch32v407_usbhs_device.c', 'dev_hid_os_compat_desc', 1,
     '扩展兼容 ID 的原样转发（续包走 pUSBHS_Descr）')
# ★ 故障码通路：固件上报 → 主机保存 → 界面显示（少一环就是"板子坏了但看不出来"）
need('User/main.c', 'report_fault_state',                1, '主循环里把故障态变化推给上位机')
need('User/dispatch.c', 'fault_code',                    1, '故障码写进 CMD_GET_STATS 的负载')
need('User/proto.h', 'EVT_FAULT',                        1, '故障事件码（固件侧定义）')
need('../Apotheosis/mouse/janus/janus_connection.cpp', 'kEvtFault', 1, '主机侧接住故障事件')
need('../qt_ui/pages/HardwarePage.cpp', 'boardFaultCode', 1, '界面把故障码显示出来')
# ★ 序号回显：固件写、主机校验（两端都要有，缺一边等于没有）
need('User/dispatch.c', 'RESP_SEQ_ECHO_LEN',             4, '固件在两个查询响应里回显 SEQ')
need('../Apotheosis/mouse/janus/janus_connection.cpp', 'kSeqEchoLen', 1, '主机按回显做严格匹配')
need('User/host_hid.c', 'TIM3_Init',             1, '主机栈的 1ms 轮询节拍')
flush()

print()
print("=== B. 主机侧：JANUS 后端的挂载点（缺任何一处就是静默失效） ===")

need('../Apotheosis/runtime/aim_loop.cpp',           'janusDriverLocal', 2, '瞄准链接到驱动')
need('../Apotheosis/keyboard/hotkey_blocking.cpp',   'janusDriver', 1, '热键屏蔽 / 轴屏蔽')
need('../Apotheosis/keyboard/keyboard_listener.cpp', 'janusDriver', 2, '物理按键 / 键盘回读')
need('../Apotheosis/macro/macro_engine.cpp',         'janusDriver', 3, '宏注入分发')
need('../Apotheosis/config/config.cpp',              'janus_ip',    2, '配置 load / save')
need('../qt_ui/config/config_bridge.cpp',            'janusIp',     2, 'Qt 设置 ↔ 运行时配置（两个方向）')
need('../qt_ui/pages/HardwarePage.cpp',              'JANUS',       3, '下拉项 + 索引映射 + 状态/失败原因')

# ★★ 板子参数（透传模式 / 上报率 / 细分 / 克隆 / 超时 / 卡键保护）的"六处对齐"：
#    少任何一处，界面上改的值都到不了板子上，而且是**静默**的。
#
#    下面的下限都是"当前实测值"—— 也就是说**接线点只许增不许减**：
#    哪天真要减少一处（比如重构合并了两个调用），必须自己把数字改小，
#    这样"少接一根线"就不会悄悄溜过去。符号用的是 get/set 共有的子串
#    （例如 PassMode 同时匹配 janusPassMode() 与 setJanusPassMode()）。
need('../Apotheosis/config/config.h',   'janus_pass_mode', 1, '配置字段声明')
need('../Apotheosis/config/config.cpp', 'janus_pass_mode', 3, '配置 load + save（含注释行）')
need('../qt_ui/config/ConfigManager.cpp', 'PassMode', 2, 'QSettings 读写成对')
need('../qt_ui/config/config_bridge.cpp', 'PassMode', 2, 'Qt ↔ 运行时配置（两个方向）')
need('../qt_ui/pages/HardwarePage.cpp',   'PassMode', 9, '控件 + 加载 + 回写 + 连接（实测值即下限）')
need('../qt_ui/pages/HardwarePage.cpp', 'applyJanusBoardSettings', 2, '应用按钮（保存按钮会先调它）')
need('../Apotheosis/Apotheosis.cpp', 'applyJanusBoardSettingsOnConnect', 2, '★ 两个连接入口都要自动下发')
need('../Apotheosis/Apotheosis.cpp', 'janus_apply_on_connect', 1, '自动下发的开关必须被尊重')
# 波特率上限三处必须一致：固件 / 配置 / 界面档位表。
# （不一致的后果：界面里选不到合法的上限值，或者选到固件会夹回去的值 —— 静默不一致。）
if True:
    import re as _re
    def _grab(path, pat):
        t = io.open(path, encoding='utf-8', errors='ignore').read()
        m = _re.search(pat, t)
        return int(m.group(1)) if m else None
    fw  = _grab('User/app_cfg.h', r'UART_BAUD_MAX\s+(\d+)u')
    cfg = _grab('../Apotheosis/config/config.cpp', r'janus_baudrate",\s*6000000\)+\s*,\s*115200,\s*(\d+)')
    ui  = None
    t = io.open('../qt_ui/pages/HardwarePage.cpp', encoding='utf-8', errors='ignore').read()
    m = _re.search(r'kJanusBaudPresets\[\]\s*=\s*\{(.*?)\}', t, _re.S)
    if m:
        vals = [int(x) for x in _re.findall(r'\d+', m.group(1))]
        ui = max(vals) if vals else None
    if fw == cfg == ui and fw is not None:
        OK.append("  \033[32mOK\033[0m   %-26s 波特率上限三处一致 = %d" % ('UART_BAUD_MAX', fw))
    else:
        FAIL.append("  \033[31mFAIL\033[0m 波特率上限不一致：固件=%s 配置=%s 界面档位=%s"
                    % (fw, cfg, ui))
# 板子参数下发的完整性：六条命令一条都不能少（t14 在运行时也钉了同一条）
need('../Apotheosis/mouse/janus_driver.cpp', 'setPassMode',      2, '透传模式下发')
need('../Apotheosis/mouse/janus_driver.cpp', 'setRate',          2, '上报率下发')
need('../Apotheosis/mouse/janus_driver.cpp', 'setSmooth',        2, '细分下发')
need('../Apotheosis/mouse/janus_driver.cpp', 'setInjectTimeout', 2, '断连保护下发')
need('../Apotheosis/mouse/janus_driver.cpp', 'setKbdHold',       2, '键盘卡键保护下发')
need('../Apotheosis/mouse/janus_driver.cpp', 'setIdentityClone', 1, '身份策略下发')

# 结构对齐：kInputMethodIds 项数 == 下拉项数 == deviceStack 页面数
hp = '../qt_ui/pages/HardwarePage.cpp'
if os.path.isfile(hp):
    body = '\n'.join(strip_comments(io.open(hp, encoding='utf-8', errors='ignore').read()))
    def count_group(pattern):
        m = re.search(pattern, body, re.S)
        return len([x for x in m.group(1).split(',') if x.strip()]) if m else -1
    ids   = count_group(r'kInputMethodIds\[\]\s*=\s*\{(.*?)\}')
    combo = count_group(r'addItems\(\{(.*?)\}\)')
    stack = body.count('m_deviceStack->addWidget(')
    if ids > 0 and ids == combo == stack:
        OK.append("  \033[32mOK\033[0m   %-26s 结构对齐 ids=%d 下拉=%d 页面=%d"
                  % ('HardwarePage.cpp', ids, combo, stack))
    else:
        FAIL.append("  \033[31mFAIL\033[0m %-26s 结构不对齐 ids=%d 下拉=%d 页面=%d"
                    "（索引即硬件，错位会选错面板）" % ('HardwarePage.cpp', ids, combo, stack))
else:
    FAIL.append("  \033[31mFAIL\033[0m HardwarePage.cpp 文件不存在")
flush()

print()
print("=== C. 状态提醒（不算失败） ===")
print("  · USB 主机栈的**接线**现在已经齐了：TIM3 时基 + USBH_MainDeal() 由")
print("    host_hid 启动（本脚本的 A 段就钉着这两条），描述符与回调按 docs/06 补丁 6/7/8 挂好。")
print("  · ⚠ 但**一行都没在实机跑过**：真键鼠插上去能不能枚举、8K 能到多少、")
print("    板子内存够不够（固件只做过逐文件编译，没链接过）都必须上板子验证。")
print("  · 已知特性（不是 bug）：CMD_SAVE_CONFIG / RESET 会擦写 Flash，")
print("    擦写期间 CPU 取指被 Flash 占用，8K 输出会停几十毫秒 —— 属罕见的手动配置动作。")

print()
if not FAIL:
    print("\033[32m接线审计通过\033[0m")
    sys.exit(0)
print('\n'.join(FAIL))
print("\033[31m接线审计有 %d 项失败\033[0m" % len(FAIL))
sys.exit(1)
PY
