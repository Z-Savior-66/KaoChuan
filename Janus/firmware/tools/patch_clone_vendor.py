"""Apply clone wiring to the assembled WCH vendor source; fail on an unknown layout."""
from pathlib import Path
import io,os,sys
root=Path(sys.argv[1]);d=str(root)
def patch(fn,pairs,header=None):
 p=root/fn;t=p.read_text(encoding='utf-8')
 if 'JANUS_CLONE_WIRING_V110' in t:return
 for old,new in pairs:
  count=1
  if isinstance(new,tuple):new,count=new
  if t.count(old)!=count:raise SystemExit(f'{fn}: clone patch expected {count} anchors, got {t.count(old)}: {old[:90]}')
  t=t.replace(old,new,count)
 if header:t=header+t
 p.write_text('/* JANUS_CLONE_WIRING_V110 */\n'+t,encoding='utf-8',newline='\n')
DEV = 'ch32v407_usbhs_device.c'
patch(DEV, [
    # 1) 设备描述符
    ("""                                pUSBHS_Descr = MyDevDescr;
                                len = DEF_USBD_DEVICE_DESC_LEN;""",
     """                                /* [docs/06 补丁 6] 走本工程 getter：
                                 * 克隆生效时返回真设备的描述符 */
                                pUSBHS_Descr = dev_hid_dev_desc();
                                len = DEF_USBD_DEVICE_DESC_LEN;"""),
    # 2) 配置描述符（长度也必须用克隆的实际长度）
    ("""                            case USB_DESCR_TYP_CONFIG:
                                pUSBHS_Descr = MyCfgDescr;
                                len = DEF_USBD_CONFIG_DESC_LEN;
                                break;""",
     """                            case USB_DESCR_TYP_CONFIG:
                            {
                                uint16_t _cfg_len = 0u;
                                pUSBHS_Descr = dev_hid_cfg_desc(&_cfg_len);
                                len = _cfg_len;
                                break;
                            }"""),
    # 3) HID 描述符：原来是 &MyCfgDescr[18] / [43] 两个硬编码偏移
    ("""                                if(USBHS_SetupReqIndex == 0x00)
                                {
                                    pUSBHS_Descr = &MyCfgDescr[18];
                                    len = 9;
                                }
                                else if(USBHS_SetupReqIndex == 0x01)
                                {
                                    pUSBHS_Descr = &MyCfgDescr[43];
                                    len = 9;
                                }
                                else
                                {
                                    errflag = 0xFF;
                                }""",
     """                                /* [docs/06 补丁 6] 不写死偏移（克隆布局可变）：
                                 * ★ 按**接口号**取（不能用"0=键盘 1=鼠标"猜：
                                 *  克隆之后接口编号来自真设备，还可能夹着厂商接口） */
                                {
                                    uint16_t _hlen = 0u;
                                    pUSBHS_Descr = dev_hid_hid_desc_for_iface((uint8_t)USBHS_SetupReqIndex, &_hlen);
                                    len = _hlen;
                                    if(pUSBHS_Descr == 0) { errflag = 0xFF; }
                                }"""),
    # 9) 端点初始化：把克隆出来的端点也补上（总线复位时本函数会被调用）
    ("""    USBHSD->UEP_TX_TOG_AUTO = USBHS_UEP1_T_EN | USBHS_UEP2_T_EN;
}""",
     """    USBHSD->UEP_TX_TOG_AUTO = USBHS_UEP1_T_EN | USBHS_UEP2_T_EN;

    /* [docs/06 补丁 9] ★ 克隆出来的端点（厂商接口的 EP3..EP7）也要补上。
     *   本函数在**每次总线复位**时都会被调用（被控机枚举前会复位总线），
     *   而它上面这行是"整体赋值" —— 不补的话我们配好的端点每次枚举都会被清掉，
     *   被控机访问厂商接口时得到的是**超时**（不是 NAK），驱动就认不出设备。
     *   没有克隆时 dev_hid_arm_endpoints() 是空操作，不影响自带布局。 */
    dev_hid_arm_endpoints();
}"""),
    # 4) 报表描述符
    ("""                                if(USBHS_SetupReqIndex == 0x00)
                                {
                                    pUSBHS_Descr = KeyRepDesc;
                                    len = DEF_USBD_REPORT_DESC_LEN_KB;
                                }
                                else if(USBHS_SetupReqIndex == 0x01)
                                {
                                    pUSBHS_Descr = MouseRepDesc;
                                    len = DEF_USBD_REPORT_DESC_LEN_MS;
                                }
                                else
                                {
                                    errflag = 0xFF;
                                }""",
     """                                /* [docs/06 补丁 6] 同上：按接口号取；辅助接口没有我们的报表 → STALL */
                                {
                                    uint16_t _rlen = 0u;
                                    pUSBHS_Descr = dev_hid_report_desc_for_iface((uint8_t)USBHS_SetupReqIndex, &_rlen);
                                    len = _rlen;
                                    if(pUSBHS_Descr == 0) { errflag = 0xFF; }
                                }"""),
    # 5) 字符串描述符（索引与 DEF_STRING_DESC_* 一致：0..3）
    ("""                                case DEF_STRING_DESC_LANG:
                                    pUSBHS_Descr = MyLangDescr;
                                    len = DEF_USBD_LANG_DESC_LEN;
                                    break;""",
     """                                case DEF_STRING_DESC_LANG:
                                {
                                    uint16_t _slen = 0u;
                                    pUSBHS_Descr = dev_hid_string_desc(0u, &_slen);
                                    len = _slen;
                                    break;
                                }"""),
    ("""                                case DEF_STRING_DESC_MANU:
                                    pUSBHS_Descr = MyManuInfo;
                                    len = DEF_USBD_MANU_DESC_LEN;
                                    break;""",
     """                                case DEF_STRING_DESC_MANU:
                                {
                                    uint16_t _slen = 0u;
                                    pUSBHS_Descr = dev_hid_string_desc(1u, &_slen);
                                    len = _slen;
                                    break;
                                }"""),
    ("""                                case DEF_STRING_DESC_PROD:
                                    pUSBHS_Descr = MyProdInfo;
                                    len = DEF_USBD_PROD_DESC_LEN;
                                    break;""",
     """                                case DEF_STRING_DESC_PROD:
                                {
                                    uint16_t _slen = 0u;
                                    pUSBHS_Descr = dev_hid_string_desc(2u, &_slen);
                                    len = _slen;
                                    break;
                                }"""),
    ("""                                case DEF_STRING_DESC_SERN:
                                    pUSBHS_Descr = MySerNumInfo;
                                    len = DEF_USBD_SN_DESC_LEN;
                                    break;""",
     """                                case DEF_STRING_DESC_SERN:
                                {
                                    uint16_t _slen = 0u;
                                    pUSBHS_Descr = dev_hid_string_desc(3u, &_slen);
                                    len = _slen;
                                    break;
                                }"""),
    # 6) 远端唤醒能力位也从"当前生效的配置描述符"读
    ("""                                    if(MyCfgDescr[7] & 0x20)""",
     """                                    if(dev_hid_cfg_desc(0)[7] & 0x20)
                                        /* [docs/06 补丁 6] 不写死 MyCfgDescr */"""),
    # 13) ★ MS OS 的 0xEE 字符串（WinUSB 绑定用）
    ("""                                case DEF_STRING_DESC_SERN:
                                {
                                    uint16_t _slen = 0u;
                                    pUSBHS_Descr = dev_hid_string_desc(3u, &_slen);
                                    len = _slen;
                                    break;
                                }

                                default:
                                    errflag = 0xFF;
                                    break;""",
     """                                case DEF_STRING_DESC_SERN:
                                {
                                    uint16_t _slen = 0u;
                                    pUSBHS_Descr = dev_hid_string_desc(3u, &_slen);
                                    len = _slen;
                                    break;
                                }

                                /* [docs/06 补丁 13] ★ MS OS 的 0xEE 字符串（WinUSB 绑定用）。
                                 * 厂商的配置软件通过 WinUSB 打开设备时，Windows 会先来要这一份；
                                 * 我们把真设备那份原样抓下来转发。没有克隆时返回 0 → 照旧 STALL。 */
                                case 0xEE:
                                {
                                    uint16_t _olen = 0u;
                                    pUSBHS_Descr = dev_hid_os_string_desc(&_olen);
                                    len = _olen;
                                    if(pUSBHS_Descr == 0) { errflag = 0xFF; }
                                    break;
                                }

                                default:
                                    errflag = 0xFF;
                                    break;"""),
    # 14a) ★ MS OS 扩展兼容 ID：setup 阶段（厂商请求）
    ("""                    if((USBHS_SetupReqType & USB_REQ_TYP_MASK) != USB_REQ_TYP_STANDARD)
                    {
                        /* usb non-standard request processing */
                        if((USBHS_SetupReqType & USB_REQ_TYP_MASK) == USB_REQ_TYP_CLASS)
                        {""",
     """                    if((USBHS_SetupReqType & USB_REQ_TYP_MASK) != USB_REQ_TYP_STANDARD)
                    {
                        /* usb non-standard request processing */
                        if((USBHS_SetupReqType & USB_REQ_TYP_MASK) == USB_REQ_TYP_VENDOR)
                        {
                            /* [docs/06 补丁 14] ★ MS OS "扩展兼容 ID"（WinUSB 绑定用）。
                             * 请求码来自 0xEE 串，索引 4；我们把真设备那一份原样发回去。
                             * 对不上/没抓到 → errflag=0xFF → 按规矩 STALL。 */
                            uint16_t _cn = 0u;
                            uint8_t *_cd = (uint8_t *)dev_hid_os_compat_desc(
                                               (uint8_t)USBHS_SetupReqCode,
                                               (uint16_t)USBHS_SetupReqIndex, &_cn);
                            if(_cd != 0 && _cn != 0u)
                            {
                                if(USBHS_SetupReqLen > _cn) { USBHS_SetupReqLen = _cn; }
                                len = (USBHS_SetupReqLen >= DEF_USBD_UEP0_SIZE)
                                      ? DEF_USBD_UEP0_SIZE : USBHS_SetupReqLen;
                                memcpy(USBHS_EP0_Buf, _cd, len);
                                pUSBHS_Descr = _cd + len;
                            }
                            else
                            {
                                errflag = 0xFF;
                            }
                        }
                        else if((USBHS_SetupReqType & USB_REQ_TYP_MASK) == USB_REQ_TYP_CLASS)
                        {"""),
    # 14b) ★ MS OS 扩展兼容 ID：续包（data-in 阶段）
    ("""                if((USBHS_SetupReqType & USB_REQ_TYP_MASK) != USB_REQ_TYP_STANDARD)
                {
                    /* Non-standard request endpoint 0 Data upload */
                }""",
     """                if((USBHS_SetupReqType & USB_REQ_TYP_MASK) == USB_REQ_TYP_VENDOR)
                {
                    /* [docs/06 补丁 14] 继续发 MS OS"扩展兼容 ID"的后续包
                     * （标准请求的续包走下面的 GET_DESCRIPTOR 分支，这里对应补上） */
                    len = (USBHS_SetupReqLen >= DEF_USBD_UEP0_SIZE) ? DEF_USBD_UEP0_SIZE : USBHS_SetupReqLen;
                    memcpy(USBHS_EP0_Buf, pUSBHS_Descr, len);
                    pUSBHS_Descr += len;
                    USBHS_SetupReqLen -= len;
                    USBHSD->UEP0_TX_LEN = len;
                    USBHSD->UEP0_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
                    USBHSD->UEP0_TX_CTRL = (USBHSD->UEP0_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_ACK;
                }
                else if((USBHS_SetupReqType & USB_REQ_TYP_MASK) != USB_REQ_TYP_STANDARD)
                {
                    /* Non-standard request endpoint 0 Data upload */
                }"""),
    # 15) ★ 未处理的类请求（GET_REPORT）必须 STALL，不能回残留垃圾
    ("""                            case HID_SET_REPORT:
                                break;""",
     """                            case HID_SET_REPORT:
                                break;

                            /* [docs/06 补丁 15] ★ GET_REPORT 必须**明确 STALL**，不能"什么都不做"。
                             *
                             * 原来这个 case 不存在 → errflag 保持 0 → 走到下面通用的
                             * "end-point 0 data Tx" 里，把 EP0 缓冲里**上一次残留的字节**
                             * 当成本次响应发出去。于是主机发 GET_REPORT 会收到**一坨垃圾**
                             * 而不是 STALL —— 厂商软件用 HidD_GetFeature 读特性时报文就乱了。
                             *
                             * 这里先如实 STALL（"我不提供这个报表"）。真正的直通做法是
                             * 把它转发给真设备（见 docs/06 的直通章节），那是下一步的事。 */
                            case HID_GET_REPORT:
                                errflag = 0xFF;
                                break;"""),
], header='#include "dev_hid.h"    /* [docs/06 补丁 6] 描述符 getter */\n')


# Data/control paths, shared by both modes. Keep the vendor IRQ lightweight.
p=root/DEV;t=p.read_text(encoding='utf-8')
if 'JANUS_CLONE_BRIDGE_V110' not in t:
 def replace(old,new):
  global t
  if t.count(old)!=1:raise SystemExit(f'{DEV}: bridge expected one anchor: {old[:90]}')
  t=t.replace(old,new,1)
 replace('USBHSD->BASE_MODE = USBHS_UD_SPEED_HIGH;', 'USBHSD->BASE_MODE = dev_hid_usb_speed_mode();')
 replace('USBHS_SetupReqIndex = pUSBHS_SetupReqPak->wIndex;', 'USBHS_SetupReqIndex = pUSBHS_SetupReqPak->wIndex;\n                    if(dev_hid_control_setup(USBHS_EP0_Buf)) { break; }')
 replace('len = USBHSD->UEP0_RX_LEN;', 'len = USBHSD->UEP0_RX_LEN;\n                    if(dev_hid_control_out(USBHS_EP0_Buf,len)) { break; }')
 replace('USBHSD->UEP0_TX_CTRL &= ~USBHS_UEP_T_DONE;', 'USBHSD->UEP0_TX_CTRL &= ~USBHS_UEP_T_DONE;\n                if(dev_hid_control_in_done()) { break; }')
 replace('/* usb reset interrupt processing */','/* usb reset interrupt processing */\n        dev_hid_control_reset();')
 # Unknown string indices must be looked up by their actual index as well.
 old='                                default:\n                                    errflag = 0xFF;\n                                    break;\n                                }\n                                break;\n\n                            case USB_DESCR_TYP_QUALIF:'
 if old not in t:
  # EVT spells the next descriptor case differently; restrict to the string switch.
  a=t.index('case USB_DESCR_TYP_STRING:');b=t.index('case USB_DESCR_TYP_',a+10)
  part=t[a:b];oldpart='default:\n                                    errflag = 0xFF;'
  if part.count(oldpart)!=1:raise SystemExit('Missing string fallback')
  part=part.replace(oldpart,'default:\n                                    pUSBHS_Descr = dev_hid_string_desc((uint8_t)USBHS_SetupReqValue, &len);\n                                    if(!pUSBHS_Descr)errflag = 0xFF;');t=t[:a]+part+t[b:]
 else:
  replace(old,old.replace('errflag = 0xFF;','pUSBHS_Descr = dev_hid_string_desc((uint8_t)USBHS_SetupReqValue, &len);\n                                    if(!pUSBHS_Descr)errflag = 0xFF;'))
 # Complete every IN endpoint, including cloned mouse endpoints other than 1/2.
 a=t.index('/* end-point 2 data in interrupt */');b=t.index('else if(intflag & USBHS_UDIF_LINK_RDY)',a)
 part=t[a:b];part=part.replace('default:\n                break;','default:\n                dev_hid_endpoint_in_done(endp_num);\n                break;',1);t=t[:a]+part+t[b:]
 p.write_text('/* JANUS_CLONE_BRIDGE_V110 */\n'+t,encoding='utf-8',newline='\n')

# Re-enumeration is a new USB session. A previous SET_CONFIGURATION must not
# survive a soft detach, nor may FIFO/IRQ/address state leak across speed modes.
p=root/DEV;t=p.read_text(encoding='utf-8')
if 'JANUS_USB_SESSION_V112' not in t:
 old='        USBHS_RCC_Init(ENABLE);\n        USBHSD->CONTROL = USBHS_UD_RST_LINK | USBHS_UD_PHY_SUSPENDM;'
 new='''        USBHS_RCC_Init(ENABLE);
        NVIC_DisableIRQ(USBHS_IRQn);
        USBHSD->CONTROL = USBHS_UD_RST_SIE | USBHS_UD_RST_LINK | USBHS_UD_CLR_ALL | USBHS_UD_PHY_SUSPENDM;
        USBHS_DevConfig = 0;
        USBHS_DevAddr = 0;
        USBHS_DevSleepStatus = 0;
        USBHS_DevEnumStatus = 0;
        USBHS_SetupReqLen = 0;
        USBHSD->DEV_AD = 0;
        USBHSD->INT_FG = 0xFF;
        NVIC_ClearPendingIRQ(USBHS_IRQn);
        USBHSD->CONTROL = USBHS_UD_RST_LINK | USBHS_UD_PHY_SUSPENDM;'''
 if t.count(old)!=1:raise SystemExit('Missing USB session enable anchor')
 t=t.replace(old,new,1)
 old='        USBHSD->CONTROL = USBHS_UD_RST_SIE | USBHS_UD_RST_LINK;\n        NVIC_DisableIRQ(USBHS_IRQn);'
 new='''        NVIC_DisableIRQ(USBHS_IRQn);
        USBHSD->CONTROL = USBHS_UD_RST_SIE | USBHS_UD_RST_LINK | USBHS_UD_CLR_ALL;
        USBHS_DevConfig = 0;
        USBHS_DevAddr = 0;
        USBHS_DevEnumStatus = 0;
        USBHSD->DEV_AD = 0;
        USBHSD->INT_FG = 0xFF;
        NVIC_ClearPendingIRQ(USBHS_IRQn);'''
 if t.count(old)!=1:raise SystemExit('Missing USB session disable anchor')
 t=t.replace(old,new,1)
 p.write_text('/* JANUS_USB_SESSION_V112 */\n'+t,encoding='utf-8',newline='\n')

p=root/'app_km.c';t=p.read_text(encoding='utf-8')
if 'JANUS_CLONE_HOST_V110' not in t:
 def replace(old,new):
  global t
  if t.count(old)!=1:raise SystemExit(f'app_km.c: expected one anchor: {old[:110]}')
  t=t.replace(old,new,1)
 t='#include "clone_source.h"\n#include "clone_stream.h"\n'+t
 old='s = USBHSH_GetDeviceDescr( &RootHubDev[ usb_port ].bEp0MaxPks, DevDesc_Buf );'
 replace(old,'host_hid_capture_begin(RootHubDev[usb_port].DeviceIndex,RootHubDev[usb_port].bSpeed);\n        '+old+'\n        if(s==ERR_SUCCESS)host_hid_on_device_desc(DevDesc_Buf,18);')
 old='s = USBHSH_GetConfigDescr( RootHubDev[ usb_port ].bEp0MaxPks, Com_Buf, DEF_COM_BUF_LEN, pcfg_len );'
 replace(old,old+'\n        if(s==ERR_SUCCESS)host_hid_on_config_desc(Com_Buf,*pcfg_len);')
 old='s = USBHSH_GetDeviceDescr( &RootHubDev[ usb_port ].Device[ hub_port ].bEp0MaxPks, DevDesc_Buf );'
 replace(old,old+'\n        if(s==ERR_SUCCESS)host_hid_on_device_desc(DevDesc_Buf,18);')
 old='s = USBHSH_GetConfigDescr( RootHubDev[ usb_port ].Device[ hub_port ].bEp0MaxPks, Com_Buf, DEF_COM_BUF_LEN, &len );'
 replace(old,old+'\n        if(s==ERR_SUCCESS)host_hid_on_config_desc(Com_Buf,len);')
 replace('HID_GetHidDesr( usb_port, ep0_size, num,','HID_GetHidDesr( usb_port, ep0_size, clone_source_iface_number(index,num),')
 replace('host_hid_on_report( index, intf_num,','host_hid_on_packet( index, intf_num, in_num,')
 old='s = USBH_GetHidData( usb_port, index, intf_num, in_num, Com_Buf, &len );'
 replace(old,'if(!clone_stream_can_receive(index))continue;\n                            '+old)
 # Capture identity strings after enumeration, before buffers are reused for a different device.
 a=t.index('uint8_t KM_DealHidReportDesc(');b=t.index('uint8_t USBH_EnumHidDevice(',a)
 part=t[a:b];pos=part.rfind('    return s;');assert pos>=0
 part=part[:pos]+'    if(s==ERR_SUCCESS)host_hid_capture_strings(index,ep0_size);\n'+part[pos:];t=t[:a]+part+t[b:]
 p.write_text('/* JANUS_CLONE_HOST_V110 */\n'+t,encoding='utf-8',newline='\n')
print('Clone descriptor, source and EP0 bridge wiring verified:',root)

# API 6: instrument root-HID reads at the same boundary as downstream reads.
p=root/'app_km.c';t=p.read_text(encoding='utf-8')
if 'JANUS_HID_DIAG_V120' not in t:
 t='#include "hid_diag.h"\n'+t
 t=t.replace('s = USBH_GetHidData( usb_port, index, intf_num, in_num, Com_Buf, &len );',
             's = host_hid_read_data( usb_port, index, intf_num, in_num, Com_Buf, &len );')
 # The cadence patch below may not have run yet on a fresh EVT copy. Add the
 # backpressure hook in a final pass after all historical patches instead.
 p.write_text('/* JANUS_HID_DIAG_V120 */\n'+t,encoding='utf-8',newline='\n')

p=root/DEV;t=p.read_text(encoding='utf-8')
if 'JANUS_DYNAMIC_EP0_V110' not in t:
 t=t.replace('DEF_USBD_UEP0_SIZE','dev_hid_ep0_size()')
 t=t.replace('uint8_t USBHS_EP0_Buf[dev_hid_ep0_size()]','uint8_t USBHS_EP0_Buf[DEF_USBD_UEP0_SIZE]')
 p.write_text('/* JANUS_DYNAMIC_EP0_V110 */\n'+t,encoding='utf-8',newline='\n')

p=root/DEV;t=p.read_text(encoding='utf-8')
if 'JANUS_ENDPOINT_OUT_V110' not in t:
 t=t.replace('dev_hid_control_reset();','dev_hid_bus_reset();')
 a=t.index('/* data-out stage processing */') if '/* data-out stage processing */' in t else t.index('if(!(intst & USBHS_UDIS_EP_DIR))')
 b=t.index('/* data-in stage processing */',a)
 part=t[a:b];old='default:\n                errflag = 0xFF;'
 if part.count(old)!=1:raise SystemExit('Missing OUT endpoint IRQ anchor')
 part=part.replace(old,'default:\n                dev_hid_endpoint_out(endp_num);');t=t[:a]+part+t[b:]
 # USB1 reconnect must not gate the shared UTMI clock used by USB2.
 t=t.replace('        USBHS_RCC_Init(DISABLE);','        /* Shared UTMI clock remains enabled for USBHS2 host. */')
 p.write_text('/* JANUS_ENDPOINT_OUT_V110 */\n'+t,encoding='utf-8',newline='\n')

p=root/'app_km.c';t=p.read_text(encoding='utf-8')
if 'JANUS_SAFE_HOST_DESCRIPTORS_V110' not in t:
 a=t.index('uint8_t KM_AnalyzeConfigDesc(');start=t.index('{',a);level=1;end=start+1
 while level:
  if t[end]=='{':level+=1
  elif t[end]=='}':level-=1
  end+=1
 t=t[:start]+'{\n    clone_source_t *source=clone_source_edit(index);\n    (void)usb_port;\n    return source?host_hid_parse_config(index,source->data.cfg_desc,source->data.cfg_len):ERR_USB_UNSUPPORT;\n}'+t[end:]
 a=t.index('uint8_t KM_DealHidReportDesc(');b=t.index('uint8_t USBH_EnumHidDevice(',a)
 part=t[a:b].replace('uint8_t  s;','uint8_t  s=ERR_SUCCESS;')
 # The application parser already handled this descriptor. The demo parser only
 # understands the sample keyboard layout and has smaller length counters.
 part=part.replace('KM_AnalyzeHidReportDesc( index, num );','/* Parsed by host_hid_on_report_desc; preserve unknown fields. */')
 t=t[:a]+part+t[b:]
 # Optional string-read failures must not turn a successful HID enumeration into
 # failure, or hide an earlier failed report-descriptor read.
 a=t.index('uint8_t USBH_EnumHidDevice(');start=t.index('{',a);level=1;end=start+1
 while level:
  if t[end]=='{':level+=1
  elif t[end]=='}':level-=1
  end+=1
 part=t[a:end];part=part.replace('s = KM_DealHidReportDesc( usb_port, index, ep0_size );','s = KM_DealHidReportDesc( usb_port, index, ep0_size );\n    if(s!=ERR_SUCCESS)return s;')
 t=t[:a]+part+t[end:]
 p.write_text('/* JANUS_SAFE_HOST_DESCRIPTORS_V110 */\n'+t,encoding='utf-8',newline='\n')

p=root/'app_km.c';t=p.read_text(encoding='utf-8')
if 'JANUS_HOST_CADENCE_V110' not in t:
 a=t.index('void TIM3_IRQHandler( void )');start=t.index('{',a);level=1;end=start+1
 while level:
  if t[end]=='{':level+=1
  elif t[end]=='}':level-=1
  end+=1
 t=t[:start]+'{\n    if(TIM_GetITStatus(TIM3,TIM_IT_Update)!=RESET){\n        TIM_ClearITPendingBit(TIM3,TIM_IT_Update);host_hid_poll_tick();\n    }\n}'+t[end:]
 old='    TIM_TimeBaseInitTypeDef TIM_TimeBaseStructure = { 0 };'
 assert t.count(old)==1
 t=t.replace(old,old+'\n    RCC_ClocksTypeDef clocks;uint32_t clock;\n    RCC_GetClocksFreq(&clocks);clock=clocks.PCLK1_Frequency;\n    if((RCC->CFGR0&RCC_PPRE1)!=RCC_PPRE1_DIV1)clock*=2;\n    arr=124;psc=(uint16_t)(clock/1000000u-1u);',1)
 import re
 pattern=r'HostCtl\[ index \]\.Interface\[ intf_num \]\.InEndpTimeCount\[ in_num \] >= HostCtl\[ index \]\.Interface\[ intf_num \]\.InEndpInterval\[ in_num \]'
 t,n=re.subn(pattern,'host_hid_poll_due(index,intf_num,in_num)',t);assert n==1,n
 pattern=r'\s*HostCtl\[ index \]\.Interface\[ intf_num \]\.InEndpTimeCount\[ in_num \] %= HostCtl\[ index \]\.Interface\[ intf_num \]\.InEndpInterval\[ in_num \];'
 t,n=re.subn(pattern,'',t);assert n==1,n
 t=t.replace('clone_stream_can_receive(index)','clone_stream_can_receive_endpoint(index,HostCtl[index].Interface[intf_num].InEndpAddr[in_num])')
 p.write_text('/* JANUS_HOST_CADENCE_V110 */\n'+t,encoding='utf-8',newline='\n')

p=root/DEV;t=p.read_text(encoding='utf-8')
if 'JANUS_HID_INTERFACE_V110' not in t:
 t=t.replace('USBHS_SetupReqIndex == 0x00)','dev_hid_iface_is_keyboard((uint8_t)USBHS_SetupReqIndex))')
 t=t.replace('USBHS_SetupReqIndex == 0x01)','dev_hid_iface_is_mouse((uint8_t)USBHS_SetupReqIndex))')
 p.write_text('/* JANUS_HID_INTERFACE_V110 */\n'+t,encoding='utf-8',newline='\n')

p=root/'ch32v407_usbhs_host.c';t=p.read_text(encoding='utf-8')
if 'JANUS_CONTROL_BUDGET_V110' not in t:
 a=t.index('uint8_t USBHSH_CtrlTransfer(');start=t.index('{',a);level=1;end=start+1
 while level:
  if t[end]=='{':level+=1
  elif t[end]=='}':level-=1
  end+=1
 part=t[a:end].replace('DEF_CTRL_TRANS_TIMEOVER_CNT','USBHSH_ControlTimeout')
 t=t[:a]+'uint32_t USBHSH_ControlTimeout=DEF_CTRL_TRANS_TIMEOVER_CNT;\n'+part+t[end:]
 p.write_text('/* JANUS_CONTROL_BUDGET_V110 */\n'+t,encoding='utf-8',newline='\n')

p=root/'app_km.c';t=p.read_text(encoding='utf-8')
if 'JANUS_HID_BACKPRESSURE_V120' not in t:
 old='if(!clone_stream_can_receive_endpoint(index,HostCtl[index].Interface[intf_num].InEndpAddr[in_num]))continue;'
 assert t.count(old)==1
 t=t.replace(old,'if(!clone_stream_can_receive_endpoint(index,HostCtl[index].Interface[intf_num].InEndpAddr[in_num])){hid_diag_backpressure(index,intf_num,in_num);continue;}')
 assert 's = host_hid_read_data( usb_port, index, intf_num, in_num, Com_Buf, &len );' in t
 p.write_text('/* JANUS_HID_BACKPRESSURE_V120 */\n'+t,encoding='utf-8',newline='\n')

# The customer-reported SPLIT keyboard regression is withdrawn. Keep only the
# direct host completion-event ordering fix; no SPLIT hook is shipped.
p=root/'ch32v407_usbhs_host.c';t=p.read_text(encoding='utf-8')
if 'JANUS_HOST_COMPLETION_V120' not in t:
 old="""        USBHSH->CONTROL = USBHS_UH_HOST_ACTION | endp_pid | endp_tog | endp_number; // in(0x69)

        USBHSH->INT_FLAG = USBHS_UHIF_TRANSFER;"""
 assert t.count(old)==1
 t=t.replace(old,"""        USBHSH->INT_FLAG = USBHS_UHIF_TRANSFER;
        USBHSH->CONTROL = USBHS_UH_HOST_ACTION | endp_pid | endp_tog | endp_number;""",1)
 p.write_text('/* JANUS_HOST_COMPLETION_V120 */\n'+t,encoding='utf-8',newline='\n')

p=root/'app_km.c';t=p.read_text(encoding='utf-8')
if 'JANUS_ROOT_SPEED_V120' not in t:
 old='host_hid_capture_begin(RootHubDev[usb_port].DeviceIndex,RootHubDev[usb_port].bSpeed);'
 assert t.count(old)==1
 t=t.replace(old,'RootHubDev[usb_port].bSpeed=USBHSH_CheckRootHubPortSpeed();\n        '+old,1)
 p.write_text('/* JANUS_ROOT_SPEED_V120 */\n'+t,encoding='utf-8',newline='\n')

p=root/'app_km.c';t=p.read_text(encoding='utf-8')
if 'JANUS_KEYBOARD_RECOVERY_V120_R2' not in t:
 old='/* Handle keyboard lighting */\n                                if( HostCtl[ index ].Interface[ intf_num ].Type == DEC_KEY )'
 assert t.count(old)==1
 t=t.replace(old,old[:-2]+' && host_hid_keyboard_payload_valid(index,intf_num,Com_Buf,len) )',1)
 old='''                                USBH_ClearEndpStall( usb_port, HostCtl[ index ].Interface[ intf_num ].InEndpAddr[ in_num ] | 0x80 );
                                HostCtl[ index ].Interface[ intf_num ].InEndpTog[ in_num ] = 0x00;'''
 assert t.count(old)==1
 t=t.replace(old,'''                                if(USBH_ClearEndpStall( usb_port, HostCtl[ index ].Interface[ intf_num ].InEndpAddr[ in_num ] | 0x80 )==ERR_SUCCESS)
                                    HostCtl[ index ].Interface[ intf_num ].InEndpTog[ in_num ] = 0x00;''',1)
 p.write_text('/* JANUS_KEYBOARD_RECOVERY_V120_R2 */\n'+t,encoding='utf-8',newline='\n')

p=root/'ch32v407_usbhs_host.c';t=p.read_text(encoding='utf-8')
if 'JANUS_USB_TOKEN_V127' not in t:
 old='uint8_t USBHSH_Transact( uint8_t endp_pid_number, uint16_t endp_tog, uint32_t timeout )'
 assert t.count(old)==1
 t=t.replace(old,'static uint8_t usbhs_transact( uint8_t endp_pid_number, uint16_t endp_tog, uint32_t timeout, uint8_t attempts )',1)
 old='} while( ++trans_retry < 10 );'
 assert t.count(old)==1
 t=t.replace(old,'} while( ++trans_retry < attempts );',1)
 old='uint32_t USBHSH_ControlTimeout=DEF_CTRL_TRANS_TIMEOVER_CNT;'
 assert t.count(old)==1
 t=t.replace(old,'''uint8_t USBHSH_Transact(uint8_t pid, uint16_t toggle, uint32_t timeout)
{
    return usbhs_transact(pid, toggle, timeout, 10);
}

uint8_t USBHSH_TransactOnce(uint8_t pid, uint16_t toggle)
{
    return usbhs_transact(pid, toggle, 0, 1);
}

'''+old,1)
 p.write_text('/* JANUS_USB_TOKEN_V127 */\n'+t,encoding='utf-8',newline='\n')

p=root/DEV;t=p.read_text(encoding='utf-8')
if 'JANUS_HID_PROTOCOL_V127' not in t:
 old='void USBHS_Device_Endp_Init(void)\n{'
 assert t.count(old)==1
 t=t.replace(old,old+'\n    USBHS_HidProtocol[0] = USBHS_HidProtocol[1] = 1;',1)
 old='USBHS_HidProtocol[1] = (uint8_t)USBHS_SetupReqValue;'
 assert t.count(old)==1
 t=t.replace(old,'''if(USBHS_SetupReqValue <= 1u)
                                    {
                                        if(USBHS_HidProtocol[1] != (uint8_t)USBHS_SetupReqValue)
                                            dev_hid_endpoint_in_done(2);
                                        USBHS_HidProtocol[1] = (uint8_t)USBHS_SetupReqValue;
                                    }
                                    else errflag = 0xFF;''',1)
 old='case USB_SET_INTERFACE:\n                            break;'
 assert t.count(old)==1
 t=t.replace(old,'case USB_SET_INTERFACE:\n                            if(USBHS_SetupReqValue != 0u) errflag = 0xFF;\n                            break;',1)
 p.write_text('/* JANUS_HID_PROTOCOL_V127 */\n'+t,encoding='utf-8',newline='\n')

p=root/'app_km.c';t=p.read_text(encoding='utf-8')
if 'JANUS_INTERLEAVED_EP0_V127' not in t:
 t='#include "clone_control.h"\n'+t
 old='''                        if( host_hid_poll_due(index,intf_num,in_num) )
                        {'''
 old_backpressure='                            if(!clone_stream_can_receive_endpoint(index,HostCtl[index].Interface[intf_num].InEndpAddr[in_num])){hid_diag_backpressure(index,intf_num,in_num);continue;}\n'
 assert t.count(old_backpressure)==1
 t=t.replace(old_backpressure,'',1)
 new='''                        if(!clone_stream_can_receive_endpoint(index,HostCtl[index].Interface[intf_num].InEndpAddr[in_num])) {
                            if(host_hid_poll_blocked(index,intf_num,in_num))hid_diag_backpressure(index,intf_num,in_num);
                            continue;
                        }
                        if( host_hid_poll_due(index,intf_num,in_num) )
                        {'''
 assert t.count(old)==1
 t=t.replace(old,new,1)
 a=t.index('if( host_hid_poll_due(index,intf_num,in_num) )');part=t[a:]
 old='if( HostCtl[ index ].Interface[ intf_num ].SetReport_Flag )'
 if old in part:
  part=part.replace(old,'if( HostCtl[ index ].Interface[ intf_num ].SetReport_Flag && !clone_control_host_busy(index) )',1)
 else:
  old='KB_SetReport( usb_port, index,'
  assert old not in part
 old='else if( s == ( USB_PID_STALL | ERR_USB_TRANSFER ) )'
 assert part.count(old)==1
 part=part.replace(old,'else if( s == ( USB_PID_STALL | ERR_USB_TRANSFER ) && !clone_control_host_busy(index) )',1)
 p.write_text('/* JANUS_INTERLEAVED_EP0_V127 */\n'+t[:a]+part,encoding='utf-8',newline='\n')

p=root/'app_km.c';t=p.read_text(encoding='utf-8')
if 'JANUS_HID_ENUM_V128' not in t:
 for target in ('&RootHubDev[ usb_port ].bType', 'ptype'):
  call=f'USBH_AnalyseType( DevDesc_Buf, Com_Buf, {target} );'
  dest='RootHubDev[ usb_port ].bType' if target.startswith('&') else '*ptype'
  assert t.count(call)==1
  t=t.replace(call,f'{dest} = host_hid_device_class(DevDesc_Buf[4], Com_Buf, len);')
 a=t.index('{',t.index('uint8_t KM_DealHidReportDesc('))
 b=t.index('\n}',a)
 t=t[:a]+'{\n    return host_hid_capture_reports(usb_port, index, ep0_size);'+t[b:]
 # The demo rereads four optional names for debug output using a fixed LANGID
 # and the full control timeout. The application has already captured them.
 a=t.index('uint8_t USBH_EnumHidDevice(')
 b=t.index('\n}',a)
 enum=t[a:b]
 start=enum.index('    /* Get the string descriptor contained in the configuration descriptor')
 end=enum.index('    /* Get HID report descriptor */',start)
 enum=enum[:start]+enum[end:]
 start=enum.index('    /* Get USB vendor string descriptor')
 end=enum.index('    for( intf_num = 0;',start)
 enum=enum[:start]+enum[end:]
 enum=enum.replace('#if DEF_DEBUG_PRINTF\n    uint8_t  i;\n#endif\n','')
 t=t[:a]+enum+t[b:]
 p.write_text('/* JANUS_HID_ENUM_V128 */\n'+t,encoding='utf-8',newline='\n')

p=root/'ch32v407_usbhs_host.h';t=p.read_text(encoding='utf-8')
if 'JANUS_HOST_DMA_512_V129' not in t:
 old='#define USBHS_MAX_PACKET_SIZE      64'
 if t.count(old)!=1:raise SystemExit('Missing USBHS_MAX_PACKET_SIZE anchor in ch32v407_usbhs_host.h')
 t=t.replace(old,'#define USBHS_MAX_PACKET_SIZE      512',1)
 p.write_text('/* JANUS_HOST_DMA_512_V129 */\n'+t,encoding='utf-8',newline='\n')
