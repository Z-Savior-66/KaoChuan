/* Real host_hid + host_hub + HID decoding + state; simulated USB transactions. */
#include <stdio.h>
#include <string.h>
#include "host_hid.h"
#include "host_hub_km002.h"
#include "state.h"
#include "hid_diag.h"
#include "clone_source.h"
#include "customer_mixed_speed_fixture.h"
#include "customer_rog_1ace_fixture.h"
ROOT_HUB_DEVICE RootHubDev[1];
HOST_CTL HostCtl[5];
host_registers_t test_usb_host;
uint8_t Com_Buf[512], DevDesc_Buf[18];
uint32_t SystemCoreClock = 200000000u;
static unsigned failures, root_enums, device_enums, host_disables;
static uint8_t change_pending, report_pending, root_result, port_change, wide_mouse;
static uint16_t port_status;
static uint8_t selected_address;
static uint8_t forced_device=255,forced_result,clear_result,replay;
static unsigned mouse_polls[3],keyboard_polls[4];
static const uint8_t mouse16_desc[] = {
    0x05,0x01,0x09,0x02,0xA1,0x01,
    0x05,0x09,0x19,0x01,0x29,0x08,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,
    0x05,0x01,0x09,0x30,0x09,0x31,0x16,0x00,0x80,0x26,0xFF,0x7F,0x75,0x10,0x95,0x02,0x81,0x06,
    0x09,0x38,0x15,0x81,0x25,0x7F,0x75,0x08,0x95,0x01,0x81,0x06,0xC0
};
static const uint8_t consumer_desc[] = {
    0x05,0x0C,0x09,0x01,0xA1,0x01,0x75,0x10,0x95,0x01,0x81,0x00,0xC0
};
static const uint8_t keyboard_desc[]={0x05,1,0x09,6,0xA1,1,0x75,8,0x95,8,0x81,2,0xC0};
static const uint8_t mouse8_desc[] = {
    0x05,0x01,0x09,0x02,0xA1,0x01,
    0x05,0x09,0x19,0x01,0x29,0x08,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,
    0x05,0x01,0x09,0x30,0x09,0x31,0x09,0x38,0x15,0x81,0x25,0x7F,0x75,0x08,0x95,0x03,0x81,0x06,0xC0
};
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

static uint8_t enum_fixture, report_failure;
static unsigned string_reads[256], report_reads[2];
static const uint8_t langids[] = {6,3,4,8,9,4};
static const uint8_t product[] = {8,3,0x20,0x9F,0x07,0x68,'A',0};

uint8_t clone_usb_request(uint8_t device,const uint8_t setup[8],uint8_t *data,uint16_t *length)
{
    if (!enum_fixture || setup[2]==0xEE) return ERR_USB_UNSUPPORT;
    uint8_t index=setup[2], name[]={4,3,index,0};
    const uint8_t *reply=index==0?langids:index==142?product:name;
    CHECK(device==1 && setup[0]==0x80 && setup[1]==6 && setup[3]==3);
    CHECK((setup[4]|(setup[5]<<8))==(index?0x0804:0));
    CHECK((setup[6]|(setup[7]<<8))==*length);
    string_reads[index]++;
    if (index==142 && *length>reply[0]) { *length=0;return ERR_USB_TRANSFER; }
    if (*length>reply[0]) *length=reply[0];
    memcpy(data,reply,*length);
    return ERR_SUCCESS;
}

uint8_t HID_GetHidDesr(uint8_t port,uint8_t ep0,uint8_t iface,uint8_t *data,uint16_t *length)
{
    const uint8_t *descriptor=iface==3?mouse16_desc:consumer_desc;
    uint16_t expected=iface==3?sizeof(mouse16_desc):sizeof(consumer_desc);
    CHECK(enum_fixture && !port && ep0==8 && (iface==3 || iface==7));
    CHECK(*length==expected);
    unsigned call=++report_reads[iface==3?0:1];
    if (report_failure==2) return ERR_USB_DISCON;
    if (call==1 || report_failure==1) { *length=0; return ERR_USB_TRANSFER; }
    if (call==2) { *length=2;return ERR_SUCCESS; }
    memcpy(data,descriptor,expected);
    return ERR_SUCCESS;
}

static void check_composite_enumeration(void)
{
    uint8_t dev[]={18,1,0,2,0,0,0,8,0x6D,4,0x47,0xC5,0,1,170,142,200,1};
    uint8_t cfg[]={9,2,0,0,3,1,120,0x80,50, 8,11,3,2,3,0,0,255,
                   9,4,1,0,0,0xFF,0,0,120, 9,0x21,1,0,0,0,0,0,0,
                   9,4,3,0,1,3,1,2,180, 9,0x21,0x11,1,0,1,0x22,sizeof(mouse16_desc),0, 7,5,0x81,3,8,0,1,
                   9,4,7,0,1,3,0,0,180, 9,0x21,0x11,1,0,1,0x22,sizeof(consumer_desc),0, 7,5,0x82,3,8,0,1};
    cfg[2]=sizeof(cfg);
    CHECK(host_hid_device_class(0,cfg,sizeof(cfg))==USB_DEV_CLASS_HID);
    CHECK(host_hid_device_class(0,cfg,sizeof(cfg)-1)==DEF_DEV_TYPE_UNKNOWN);
    CHECK(host_hid_device_class(USB_DEV_CLASS_HUB,cfg,sizeof(cfg))==USB_DEV_CLASS_HUB);
    host_hid_capture_begin(1,USB_FULL_SPEED);
    host_hid_on_device_desc(dev,sizeof(dev));
    host_hid_on_config_desc(cfg,sizeof(cfg));
    CHECK(host_hid_parse_config(1,cfg,sizeof(cfg))==ERR_SUCCESS);
    enum_fixture=1;
    CHECK(host_hid_capture_reports(0,1,8)==ERR_SUCCESS);
    clone_source_finish(1,1);
    const clone_ctx_t *snapshot=&clone_source_edit(1)->data;
    CHECK(report_reads[0]==3 && report_reads[1]==3);
    CHECK(snapshot->rpt_mouse_len==sizeof(mouse16_desc) && !memcmp(snapshot->rpt_mouse,mouse16_desc,sizeof(mouse16_desc)));
    uint16_t n;
    const uint8_t *aux=clone_get_aux_report_desc(snapshot,7,&n);
    CHECK(aux && n==sizeof(consumer_desc) && !memcmp(aux,consumer_desc,n));
    const uint8_t *name=clone_string_for_language(snapshot,142,0x0804,&n);
    CHECK(name && n==sizeof(product) && !memcmp(name,product,n));
    CHECK(!clone_string_for_language(snapshot,142,0x0409,&n) && !n);
    CHECK(string_reads[0]==1 && string_reads[142]==3 && string_reads[120]==1 && string_reads[180]==1);
    CHECK(clone_serial_index(snapshot)!=255);
    const uint8_t ids[]={120,170,180,200,255};
    for (unsigned i=0;i<sizeof(ids);++i) {
        name=clone_string_for_language(snapshot,ids[i],0x0804,&n);
        CHECK(name && n==4 && name[2]==ids[i]);
    }
    report_failure=1;report_reads[0]=0;
    CHECK(host_hid_capture_reports(0,1,8)==DEF_REP_DESCR_GETFAIL && report_reads[0]==6);
    report_failure=2;report_reads[0]=0;
    CHECK(host_hid_capture_reports(0,1,8)==DEF_REP_DESCR_GETFAIL && report_reads[0]==1);
    CHECK(HostCtl[1].Interface[1].HidDescLen==sizeof(mouse16_desc));
    enum_fixture=report_failure=0;
    clone_source_remove(1);
}

static void configure_hub(void)
{
    RootHubDev[0].bStatus = ROOT_DEV_SUCCESS;
    RootHubDev[0].bType = USB_DEV_CLASS_HUB;
    RootHubDev[0].bAddress = 2;
    RootHubDev[0].bEp0MaxPks = 64;
    RootHubDev[0].bPortNum = 2;
    HostCtl[0].InterfaceNum = 1;
    HostCtl[0].Interface[0].InEndpNum = 1;
    HostCtl[0].Interface[0].InEndpInterval[0] = 1;
    HostCtl[0].Interface[0].InEndpTimeCount[0] = 1;
}

void TIM3_Init(uint16_t arr, uint16_t psc) { (void)arr; (void)psc; }
void USBHS_Host_Init(uint8_t enabled)
{
    if (!enabled) { host_disables++; }
    test_usb_host.CFG = 0;
}
uint8_t USBHSH_CheckRootHubPortSpeed(void)
{
    return (test_usb_host.CFG & USBHS_UH_FORCE_FS) ? USB_FULL_SPEED : USB_HIGH_SPEED;
}
void USBHSH_SetSelfAddr(uint8_t address) { selected_address = address; }
void USBH_MainDeal(void)
{
    unsigned i;
    for(i=0;i<8;i++)host_hid_poll_tick();
    if (RootHubDev[0].bStatus == ROOT_DEV_DISCONNECT) { configure_hub(); }
    for (i = 0; i < 5; i++) { HostCtl[i].Interface[0].InEndpTimeCount[0]++; }
}
uint8_t USBH_EnumRootDevice(uint8_t port)
{
    (void)port; root_enums++;
    if (root_result == ERR_SUCCESS) { configure_hub(); }
    return root_result;
}
uint8_t USBH_EnumHubDevice(uint8_t port, uint8_t ep0)
{
    (void)port; (void)ep0; configure_hub(); return ERR_SUCCESS;
}
uint8_t USBH_GetHidData(uint8_t port, uint8_t index, uint8_t intf, uint8_t endpoint,
                        uint8_t *buffer, uint16_t *length)
{
    (void)port; (void)intf; (void)endpoint;
    if(index==forced_device)return forced_result;
    if(replay && index==1){mouse_polls[intf]++;return 0x2A;}
    if(replay && index==2){keyboard_polls[intf]++;return 0x2A;}
    if (index == 0 && change_pending) { buffer[0] = 1u << 2; *length = 1; return ERR_SUCCESS; }
    if (index == 2 && report_pending) {
        const uint8_t report[4] = {0, 7, (uint8_t)-3, 0};
        const uint8_t wide_report[6] = {0,0,0,7,0,0};
        if (wide_mouse) { memcpy(buffer,wide_report,sizeof(wide_report)); *length=sizeof(wide_report); }
        else { memcpy(buffer, report, sizeof(report)); *length = sizeof(report); }
        report_pending = 0;
        return ERR_SUCCESS;
    }
    return ERR_USB_UNKNOWN;
}
uint8_t HUB_GetPortStatus(uint8_t port, uint8_t ep0, uint8_t hub_port, uint8_t *buffer)
{
    (void)port; (void)ep0; CHECK(hub_port == 2);
    buffer[0] = (uint8_t)port_status; buffer[1] = (uint8_t)(port_status >> 8);
    buffer[2] = port_change; buffer[3] = 0;
    return ERR_SUCCESS;
}
uint8_t HUB_ClearPortFeature(uint8_t p, uint8_t e, uint8_t h, uint8_t f)
{
    (void)p; (void)e; (void)h;
    if (f==HUB_C_PORT_CONNECTION) { port_change &= (uint8_t)~1u; }
    return ERR_SUCCESS;
}
uint8_t HUB_SetPortFeature(uint8_t p, uint8_t e, uint8_t h, uint8_t f)
{ (void)p; (void)e; (void)h; (void)f; return ERR_SUCCESS; }
uint8_t USBH_EnumHubPortDevice(uint8_t port, uint8_t slot, uint8_t *addr, uint8_t *type)
{
    (void)port; CHECK(slot == 1); CHECK(selected_address == 0);
    device_enums++; change_pending = 0; *addr = 4; *type = USB_DEV_CLASS_HID;
    RootHubDev[0].Device[slot].bEp0MaxPks = 8;
    DevDesc_Buf[8] = 0x34; DevDesc_Buf[9] = 0x12;
    DevDesc_Buf[10] = 0x78; DevDesc_Buf[11] = 0x56;
    return ERR_SUCCESS;
}
uint8_t USBH_EnumHidDevice(uint8_t port, uint8_t index, uint8_t ep0)
{
    (void)port; (void)ep0;
    HostCtl[index].InterfaceNum = 1;
    HostCtl[index].Interface[0].Type = DEC_MOUSE;
    HostCtl[index].Interface[0].InEndpNum = 1;
    HostCtl[index].Interface[0].InEndpInterval[0] = 1;
    HostCtl[index].Interface[0].InEndpTimeCount[0] = 1;
    if (wide_mouse) { host_hid_on_report_desc(index,0,mouse16_desc,sizeof(mouse16_desc)); }
    else { host_hid_on_report_desc(index,0,mouse8_desc,sizeof(mouse8_desc)); }
    return ERR_SUCCESS;
}
uint8_t USBH_ClearEndpStall(uint8_t p, uint8_t e) { (void)p; (void)e; return clear_result; }
void KB_AnalyzeKeyValue(uint8_t i, uint8_t n, uint8_t *b, uint16_t l)
{ (void)i; (void)n; (void)b; (void)l; }
uint8_t KB_SetReport(uint8_t p, uint8_t i, uint8_t e, uint8_t n)
{ (void)p; (void)i; (void)e; (void)n; return ERR_SUCCESS; }
void Delay_Ms(uint32_t ms) { (void)ms; }
void safety_feed_watchdog(void) { }
void link_log(const char *fmt, ...) { (void)fmt; }
void link_poll_fast(void){}
void dispatch_async_buttons(void) { }
void dispatch_async_keys(void) { }
void dispatch_async_event(uint8_t evt, uint8_t arg) { (void)evt; (void)arg; }

static void reset_fixture(void)
{
    state_init();
    change_pending = report_pending = root_result = 0;
    root_enums = device_enums = host_disables = 0;
    port_status = 0x0103;
    port_change=0x10; wide_mouse=0;
    forced_device=255;forced_result=clear_result=replay=0;
    memset(mouse_polls,0,sizeof(mouse_polls));memset(keyboard_polls,0,sizeof(keyboard_polls));
    host_hid_init();
}

int main(void)
{
    unsigned i;
    state_out_t out;
    uint8_t keys[6] = {4, 0, 0, 0, 0, 0};
    puts("Host idle, FS fallback, HS path and mouse report integration");

    reset_fixture();
    check_composite_enumeration();
    reset_fixture();
    for (i = 0; i < 50; i++) { host_hid_task(); }
    CHECK(root_enums == 0);  /* Ordinary ERR_USB_UNKNOWN must never reset the bus. */
    CHECK(device_enums == 0);

    reset_fixture(); change_pending = report_pending = 1;
    state_real_set_present(3, 1); state_real_set_buttons(1); state_real_set_keyboard(1, keys);
    host_hid_task();
    CHECK(root_enums == 1); CHECK(device_enums == 0);
    CHECK(test_usb_host.CFG & USBHS_UH_FORCE_FS);
    CHECK(RootHubDev[0].bSpeed == USB_FULL_SPEED);
    CHECK(g_real.present == 0 && g_real.btn_mask == 0 && g_real.kbd_mod == 0 && g_real.kbd_keys[0] == 0);
    host_hid_task();
    CHECK(device_enums == 1); CHECK(g_real.present == 2);
    state_take_output(&out, state_now_ms()); CHECK(out.dx == 7 && out.dy == -3);
    CHECK(selected_address == 2);
    for (i = 0; i < 50; i++) { host_hid_task(); }
    CHECK(root_enums == 1); CHECK(device_enums == 1); CHECK(host_disables == 0);

    /* A fast replacement is connected again before the host sees a disconnected sample. */
    HostCtl[1].Interface[0].Type=DEC_KEY;
    host_hid_on_report_desc(1,0,keyboard_desc,sizeof(keyboard_desc));
    host_hid_on_device(1,1,0x3554,0xFA09);
    {
        const uint8_t keyboard_report[8]={1,0,4,0,0,0,0,0};
        host_hid_on_report(1,0,keyboard_report,sizeof(keyboard_report));
    }
    change_pending=report_pending=wide_mouse=1; port_change=0x11;
    host_hid_task();
    state_take_output(&out,state_now_ms());
    CHECK(device_enums==2 && out.dx==0 && out.dy==7 && out.wheel==0);
    CHECK(g_real.present==3 && g_real.kbd_mod==1 && g_real.kbd_keys[0]==4);
    change_pending=1; port_status=0x0100;
    host_hid_task();
    CHECK(g_real.present==1 && g_real.kbd_mod==1 && g_real.kbd_keys[0]==4);

    reset_fixture(); change_pending = 1; port_status = 0x0503;
    host_hid_task(); CHECK(root_enums == 0 && device_enums == 1);
    CHECK(!(test_usb_host.CFG & USBHS_UH_FORCE_FS));

    reset_fixture(); change_pending = 1; root_result = DEF_DEV_DESCR_GETFAIL;
    host_hid_task(); CHECK(root_enums == 1 && RootHubDev[0].bStatus == ROOT_DEV_FAILED);
    for (i = 0; i < 10; i++) { host_hid_task(); }
    CHECK(root_enums == 1); CHECK(device_enums == 0);

    reset_fixture();
    host_hid_on_report_desc(2,0,mouse16_desc,sizeof(mouse16_desc));
    host_hid_on_report_desc(2,1,consumer_desc,sizeof(consumer_desc));
    host_hid_on_device(2,1,0x249A,0x5C2F);
    {
        const uint8_t report16[6] = {0,0,0,7,0,0};
        host_hid_on_report(2,0,report16,sizeof(report16));
        state_take_output(&out,state_now_ms());
        CHECK(out.dx == 0 && out.dy == 7 && out.wheel == 0);
    }

    /* Two ports, multiple interfaces, both insertion orders, independent held state. */
    for (i=0; i<2; i++) {
        const uint8_t key_report[8]={1,0,4,0,0,0,0,0};
        const uint8_t mouse_report[6]={3,0,0,7,0,0};
        const uint8_t extra_mouse[4]={4,1,2,0};
        unsigned order;
        reset_fixture();
        for (order=0; order<2; order++) {
            uint8_t device = (order == i) ? 1u : 2u;
            if (device == 1) {
                HostCtl[1].Interface[0].Type=DEC_KEY;
                host_hid_on_report_desc(1,0,keyboard_desc,sizeof(keyboard_desc));
                host_hid_on_report_desc(1,1,mouse8_desc,sizeof(mouse8_desc));
                host_hid_on_device(1,1,0x3554,0xFA09);
            } else {
                host_hid_on_report_desc(2,0,mouse16_desc,sizeof(mouse16_desc));
                host_hid_on_report_desc(2,1,consumer_desc,sizeof(consumer_desc));
                host_hid_on_device(2,1,0x249A,0x5C2F);
            }
        }
        CHECK(g_real.present == 3);
        host_hid_on_report(1,0,key_report,sizeof(key_report));
        host_hid_on_report(2,0,mouse_report,sizeof(mouse_report));
        host_hid_on_report(2,1,extra_mouse,sizeof(extra_mouse)); /* Consumer data is ignored. */
        state_take_output(&out,state_now_ms());
        CHECK(out.dx==0 && out.dy==7 && out.wheel==0 && out.btn_mask==3);
        CHECK(out.kbd_mod==1 && out.kbd_keys[0]==4);
        host_hid_on_report(1,1,extra_mouse,sizeof(extra_mouse));
        state_take_output(&out,state_now_ms());
        CHECK(out.dx==1 && out.dy==2 && out.wheel==0 && out.btn_mask==7);
        host_hid_forget_device(1);
        CHECK(g_real.present==2 && g_real.btn_mask==3 && g_real.kbd_mod==0);
        host_hid_on_report(2,0,mouse_report,sizeof(mouse_report));
        state_take_output(&out,state_now_ms());
        CHECK(out.dx==0 && out.dy==7 && out.wheel==0);
        host_hid_forget_device(2); CHECK(g_real.present==0 && g_real.btn_mask==0);
    }

    /* Exercise the actual descriptor provider, metadata and hot-plug generation guard. */
    reset_fixture();
    {
        const uint8_t device_desc[18]={18,1,0,2,0,0,0,64,5,11,0x34,0x12,0,1,0,0,0,1};
        const uint8_t config[25]={9,2,25,0,1,1,0,0x80,50,9,4,3,0,1,3,0,2,0,7,5,0x83,3,64,0,1};
        uint8_t q[10]={1,1},reply[63];uint32_t generation;
        host_hid_capture_begin(1,USB_FULL_SPEED);host_hid_on_device_desc(device_desc,18);
        host_hid_on_config_desc(config,sizeof(config));
        HostCtl[1].InterfaceNum=1;HostCtl[1].Interface[0].InEndpNum=1;
        HostCtl[1].Interface[0].InEndpAddr[0]=3;HostCtl[1].Interface[0].InEndpSize[0]=64;
        host_hid_on_report_desc(1,0,mouse16_desc,sizeof(mouse16_desc));host_hid_on_device(1,1,0x0B05,0x1234);
        CHECK(hid_diag_query(q,sizeof(q),reply)==36 && !reply[5] && reply[12+1]==1 && reply[12+3]==1);
        generation=(uint32_t)reply[8]|((uint32_t)reply[9]<<8)|((uint32_t)reply[10]<<16)|((uint32_t)reply[11]<<24);
        memcpy(q+6,reply+8,4);q[0]=2;
        CHECK(hid_diag_query(q,sizeof(q),reply)==39 && reply[12]==25 && !memcmp(reply+14,config,25));
        q[0]=3;CHECK(hid_diag_query(q,sizeof(q),reply)>14 && !reply[5] && reply[12]==sizeof(mouse16_desc));
        CHECK(!memcmp(reply+14,mouse16_desc,sizeof(mouse16_desc)>49?49:sizeof(mouse16_desc)));
        q[0]=6;CHECK(hid_diag_query(q,sizeof(q),reply)==26 && reply[13]==3 && reply[18]==3 && reply[22]==64);
        host_hid_forget_device(1);CHECK(hid_diag_query(q,sizeof(q),reply)==12 && reply[5]==2);
        CHECK(generation!=((uint32_t)reply[8]|((uint32_t)reply[9]<<8)|((uint32_t)reply[10]<<16)|((uint32_t)reply[11]<<24)));
    }
    /* Replay the customer's FS descriptors through the shipping direct-I/O path.
     * The primary mouse endpoint gets 1ms service; auxiliary endpoints keep 10ms. */
    reset_fixture();configure_hub();test_usb_host.CFG=USBHS_UH_FORCE_FS;
    RootHubDev[0].bSpeed=USB_FULL_SPEED;replay=1;
    {
        const uint8_t desc[18]={18,1,0,2,0,0,0,64,0x6D,4,0x4D,0xC5,0,1,0,0,0,1};
        uint8_t d;unsigned n,j;
        for(d=1;d<=2;d++){
            HUB_DEVICE *device=&RootHubDev[0].Device[d-1];
            const uint8_t *cfg=d==1?logitech_fs_config:rog_fs_config;
            uint16_t size=d==1?sizeof(logitech_fs_config):sizeof(rog_fs_config);
            device->bStatus=ROOT_DEV_SUCCESS;device->bType=USB_DEV_CLASS_HID;
            device->bAddress=(uint8_t)(d+2);device->DeviceIndex=d;device->bSpeed=USB_FULL_SPEED;
            device->bEp0MaxPks=8;host_hid_capture_begin(d,USB_FULL_SPEED);
            if(d==1)host_hid_on_device_desc(desc,18);
            host_hid_on_config_desc(cfg,size);CHECK(host_hid_parse_config(d,cfg,size)==0);
            host_hid_on_device(d,1,d==1?0x046D:0x0B05,d==1?0xC54D:0x1A07);
        }
        for(n=0;n<1000;n++)host_hid_task(); /* Original fixture advances 1ms/task. */
        CHECK(mouse_polls[0]==1000 && mouse_polls[1]==100 && mouse_polls[2]==100);
        for(j=0;j<4;j++)CHECK(keyboard_polls[j]==1000);
        CHECK(root_enums==0 && HostCtl[1].Interface[0].InEndpInterval[0]==10);
        CHECK(host_hid_poll_period_us(1,0,0)==1000);
        printf("Direct FS replay: mouse=%u/s, auxiliaries=%u,%u/s; keyboard=%u,%u,%u,%u/s\n",
            mouse_polls[0],mouse_polls[1],mouse_polls[2],keyboard_polls[0],keyboard_polls[1],keyboard_polls[2],keyboard_polls[3]);
    }

    /* Valid press/release and held keys survive NAKs; malformed keyboard packets
     * cannot overwrite the held state or become phantom mouse/keyboard input. */
    reset_fixture();
    {
        const uint8_t press[8]={1,0,4,0,0,0,0,0},other[8]={2,0,5,0,0,0,0,0},up[8]={0};
        const uint8_t bad_reserved[8]={0xFF,1,6,0,0,0,0,0};
        const uint8_t rollover[8]={0,0,1,1,1,1,1,1};
        const uint8_t alien_mouse[13]={0xFF,0,7,8,9,10,11,12,13,14,15,16,17};
        const uint8_t mouse[4]={3,0,0,0};uint8_t buffer[512];uint16_t length=0;unsigned n;
        host_hid_on_report_desc(1,0,keyboard_desc,sizeof(keyboard_desc));host_hid_on_device(1,1,0x0B05,0x1A07);
        host_hid_on_report_desc(2,0,keyboard_desc,sizeof(keyboard_desc));host_hid_on_device(2,1,0x1111,0x2222);
        host_hid_on_report_desc(3,0,mouse8_desc,sizeof(mouse8_desc));host_hid_on_device(3,1,0x3333,0x4444);
        host_hid_on_report(1,0,press,8);host_hid_on_report(2,0,other,8);host_hid_on_report(3,0,mouse,4);
        CHECK(g_real.kbd_mod==3 && g_real.kbd_keys[0]==4 && g_real.kbd_keys[1]==5 && g_real.btn_mask==3);
        host_hid_on_report(1,0,bad_reserved,8);host_hid_on_report(1,0,rollover,8);
        host_hid_on_report(1,0,alien_mouse,sizeof(alien_mouse));host_hid_on_report(1,0,press,7);
        CHECK(g_real.kbd_mod==3 && g_real.kbd_keys[0]==4 && g_real.kbd_keys[1]==5);
        forced_device=1;forced_result=0x2A;
        for(n=0;n<200;n++){state_tick_1ms();host_hid_read_data(0,1,0,0,buffer,&length);}
        CHECK(g_real.kbd_mod==3 && g_real.kbd_keys[0]==4); /* Healthy long hold. */
        forced_result=ERR_USB_UNKNOWN;host_hid_read_data(0,1,0,0,buffer,&length);
        for(n=0;n<25;n++)state_tick_1ms();host_hid_read_data(0,1,0,0,buffer,&length);
        CHECK(g_real.kbd_mod==3); /* A transient error does not release a key. */
        for(n=0;n<25;n++)state_tick_1ms();host_hid_read_data(0,1,0,0,buffer,&length);
        CHECK(g_real.kbd_mod==2 && g_real.kbd_keys[0]==5 && g_real.btn_mask==3);
        host_hid_on_report(1,0,press,8);forced_result=0x2A;host_hid_read_data(0,1,0,0,buffer,&length);
        for(n=0;n<60;n++)state_tick_1ms();host_hid_read_data(0,1,0,0,buffer,&length);
        CHECK(g_real.kbd_mod==3 && g_real.kbd_keys[0]==4); /* NAK resets error streak. */
        forced_result=ERR_USB_DISCON;host_hid_read_data(0,1,0,0,buffer,&length);
        CHECK(g_real.kbd_mod==2 && g_real.kbd_keys[0]==5 && g_real.btn_mask==3);
        host_hid_on_report(1,0,press,8);host_hid_on_report(1,0,up,8);
        CHECK(g_real.kbd_mod==2 && g_real.kbd_keys[0]==5);
        host_hid_on_report(2,0,up,8);CHECK(!g_real.kbd_mod && !g_real.kbd_keys[0]);
    }
    /* The same validation must accept a valid Report-ID keyboard and its release. */
    reset_fixture();
    {
        const uint8_t desc[]={0x05,1,0x09,6,0xA1,1,0x85,7,0x75,8,0x95,8,0x81,2,0xC0};
        const uint8_t down[9]={7,1,0,4,0,0,0,0,0},up[9]={7,0,0,0,0,0,0,0,0};
        uint8_t too_long[10]={7,0,0,5,0,0,0,0,0,0};
        host_hid_on_report_desc(1,0,desc,sizeof(desc));host_hid_on_device(1,1,0x0B05,0x1A07);
        host_hid_on_report(1,0,down,9);CHECK(g_real.kbd_mod==1 && g_real.kbd_keys[0]==4);
        host_hid_on_report(1,0,too_long,10);CHECK(g_real.kbd_mod==1 && g_real.kbd_keys[0]==4);
        host_hid_on_report(1,0,up,9);CHECK(!g_real.kbd_mod && !g_real.kbd_keys[0]);
    }
    /* Failed CLEAR_FEATURE must retain the DATA toggle; only a successful clear
     * synchronizes both sides to DATA0. */
    reset_fixture();change_pending=1;port_status=0x0503;host_hid_task();
    forced_device=2;forced_result=0x2E;clear_result=ERR_USB_UNKNOWN;
    HostCtl[2].Interface[0].InEndpTog[0]=0x100;
    for(i=0;i<8;i++)host_hid_poll_tick();host_hub_hid_poll(0);
    CHECK(HostCtl[2].Interface[0].InEndpTog[0]==0x100);
    clear_result=0;for(i=0;i<8;i++)host_hid_poll_tick();host_hub_hid_poll(0);
    CHECK(HostCtl[2].Interface[0].InEndpTog[0]==0);

    /* Replay the real configuration; reports below are explicitly synthetic,
     * because this customer's HID enumeration never reached report capture. */
    reset_fixture();
    {
        uint8_t dev[18]={18,1,0,2,0,0,0,64,5,11,0xCE,0x1A};
        const uint8_t move[4]={3,7,0xFD,0},down[8]={1,0,4,0,0,0,0,0};
        uint8_t six[166],q[10]={6,1,5,0},answer[63];
        const uint8_t extra[]={9,4,9,0,1,3,1,1,0,9,0x21,0x11,1,0,1,0x22,sizeof(keyboard_desc),0,7,5,0x87,3,8,0,1};
        host_hid_capture_begin(1,1);host_hid_on_device_desc(dev,sizeof(dev));
        host_hid_on_config_desc(customer_rog_1ace_config,sizeof(customer_rog_1ace_config));
        CHECK(host_hid_parse_config(1,customer_rog_1ace_config,sizeof(customer_rog_1ace_config))==ERR_SUCCESS);
        host_hid_on_report_desc(1,1,mouse8_desc,sizeof(mouse8_desc));host_hid_on_device(1,1,0x0B05,0x1ACE);
        host_hid_on_packet(1,1,0,move,sizeof(move));state_take_output(&out,state_now_ms());
        CHECK(out.dx==7 && out.dy==-3 && g_real.btn_mask==3);
        memcpy(six,customer_rog_1ace_config,sizeof(customer_rog_1ace_config));
        memcpy(six+sizeof(customer_rog_1ace_config),extra,sizeof(extra));six[2]=sizeof(six);six[3]=0;six[4]=6;
        host_hid_on_config_desc(six,sizeof(six));CHECK(host_hid_parse_config(1,six,sizeof(six))==ERR_SUCCESS);
        host_hid_on_report_desc(1,5,keyboard_desc,sizeof(keyboard_desc));host_hid_on_device(1,1,0x0B05,0x1ACE);
        host_hid_on_packet(1,5,0,down,sizeof(down));
        CHECK(g_real.kbd_mod==1 && g_real.kbd_keys[0]==4 && g_real.btn_mask==3);
        CHECK(hid_diag_query(q,sizeof(q),answer)==26 && !answer[5] && answer[18]==9);
        host_hid_forget_device(1);CHECK(!g_real.kbd_mod && !g_real.kbd_keys[0] && !g_real.btn_mask);
        puts("PASS: ROG configuration plus synthetic mouse input, sixth-interface keyboard/diagnostics and disconnect release");
    }
    {
        static const uint8_t pad_desc[]={5,1,9,5,0xA1,1,0x15,0,0x26,255,0,0x75,8,0x95,2,9,0x30,9,0x31,0x81,2,5,9,0x19,1,0x29,16,0x15,0,0x25,1,0x75,1,0x95,16,0x81,2,0xC0};
        uint8_t report[]={0,255,1,2},pad[20];reset_fixture();host_hid_on_report_desc(1,0,pad_desc,sizeof(pad_desc));host_hid_on_device(1,1,0x1234,0x5678);
        host_hid_on_packet(1,0,0,report,sizeof(report));state_real_gamepad(pad);
        CHECK(g_real.present==4 && !g_real.kbd_mod && !g_real.btn_mask);CHECK((pad[3]&0x10) && (pad[2]&0x80));
        CHECK((int16_t)(pad[6]|((uint16_t)pad[7]<<8))==-32767);host_hid_forget_device(1);state_real_gamepad(pad);
        CHECK(g_real.present==0 && !pad[2] && !pad[3] && !pad[6] && !pad[7]);
        puts("PASS: gamepad-only HID enumeration, decoded axes/A/RS, physical presence and disconnect neutralisation");
    }
    printf("failures=%u\n", failures);
    return failures ? 1 : 0;
}
