/* Real link_eth/dispatch/proto/state/link; only WCHNET and MCU I/O are mocked. */
#include "eth_driver.h"
#include "link.h"
#include "dispatch.h"
#include "state.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
uint8_t safety_in_fault(void){return 0;}
uint8_t dev_hid_build_clone(void){return 1;}
uint8_t dev_hid_clone_active(void){return 0;}
void dev_hid_clear_clone(void){}
static uint8_t test_mode;
void dev_hid_set_mode(uint8_t mode){test_mode=mode;}
uint8_t dev_hid_get_mode(void){return test_mode;}
uint8_t dev_hid_gamepad_layout(void){return test_mode==MODE_GAMEPAD?1:0;}
uint8_t dev_hid_get_effective_interval(void){return 1;}
void dev_hid_update_rate(void){}
void dev_hid_kick_output(void){}

static SOCK_INF socket_config;
static uint8_t pending[1536];
static uint16_t pending_len, peer_port=40001;
static u32 peer_ip=0x1507A8C0u;
static int in_library, send_budget=2, sent_count, fail_send, socket_fail, eth_priority;
static unsigned receive_burst;
static struct {uint8_t ip[4],data[71];uint16_t port,len;} sent[1000];
void stub_irq_priority(int irq,unsigned priority){if(irq==ETH_IRQn)eth_priority=(int)priority;}
uint16_t reset_trace_stage(uint16_t stage){(void)stage;return 0;}
void link_serial_init(void){}
void link_serial_set_baud(uint32_t b){(void)b;}
uint32_t link_serial_get_baud(void){return UART_BAUD_DEFAULT;}
uint8_t link_serial_tx_idle(uint8_t id){(void)id;return 1;}
void cfg_store_save(void){}
void cfg_store_reset(void){}
void cfg_store_apply(void){}
void dev_hid_set_rate(uint8_t r){(void)r;}
void dev_hid_set_identity(uint16_t v,uint16_t p){(void)v;(void)p;}
void dev_hid_get_identity(uint16_t*v,uint16_t*p){*v=DEF_USB_VID;*p=DEF_USB_PID;}
void host_hid_get_identity(uint16_t*v,uint16_t*p){*v=DEF_USB_VID;*p=DEF_USB_PID;}
void dev_hid_soft_reconnect(void){}
uint8_t dev_hid_is_enumerated(void){return 1;}
void safety_set_fault(uint8_t c){(void)c;}
void safety_clear_fault(void){}
void safety_reboot(void){}
uint32_t safety_stat_inj_sent(void){return 0;}
uint32_t safety_stat_real_sent(void){return 0;}
uint32_t safety_stat_kbd_sent(void){return 0;}
uint32_t safety_stat_hid_ticks(void){return 0;}
u8 WCHNET_GetVer(void){return WCHNET_LIB_VER;}
void WCHNET_GetMacAddr(u8*m){memset(m,1,6);}
u8 ETH_LibInit(u8*i,u8*g,u8*m,u8*a){assert(!in_library);(void)i;(void)g;(void)m;(void)a;return 0;}
u8 WCHNET_SocketCreat(u8*id,SOCK_INF*inf){*id=0;socket_config=*inf;return socket_fail?1:0;}
u8 WCHNET_SocketUdpSendTo(u8 id,u8*data,u32*len,u8*ip,u16 port)
{
    assert(!in_library && id==0 && *len<=71);
    if(fail_send || send_budget==0)return 1;
    send_budget--; assert(sent_count<1000);
    memcpy(sent[sent_count].data,data,*len); memcpy(sent[sent_count].ip,ip,4);
    sent[sent_count].len=(uint16_t)*len;sent[sent_count++].port=port;return 0;
}
void WCHNET_MainTask(void)
{
    send_budget=2;
    in_library=1;
    if(receive_burst){
        unsigned i,n=receive_burst;receive_burst=0;
        for(i=0;i<n;i++){uint8_t wire[7];uint16_t len=proto_build(wire,CMD_GET_VERSION,(uint8_t)(110+i),0,NULL,0);
            socket_config.AppCallBack(&socket_config,peer_ip,peer_port,wire,len);}
    }
    if(pending_len){uint16_t n=pending_len;pending_len=0;socket_config.AppCallBack(&socket_config,peer_ip,peer_port,pending,n);}
    in_library=0;
}
void WCHNET_TimeIsr(u16 p){(void)p;}
void WCHNET_ETHIsr(void){}
u8 WCHNET_GetGlobalInt(void){return 0;}
u8 WCHNET_GetPHYStatus(void){return 1;}
u8 WCHNET_GetSocketInt(u16 s){(void)s;return 0;}
u8 WCHNET_QueryGlobalInt(void){return 0;}
static void poll(void){g_link_eth.poll(&g_link_eth);}
static void query(uint8_t seq){pending_len=proto_build(pending,CMD_GET_VERSION,seq,0,NULL,0);poll();}
int main(void)
{
    unsigned i;proto_rx_t rx={0};proto_frame_t packet;
    state_init();dispatch_init();link_init_all();
    assert(g_link_eth.up && eth_priority==8 && socket_config.AppCallBack);
    assert(socket_config.SourPort==17890 && socket_config.DesPort==0);
    assert(!memcmp(socket_config.IPAddr,"\0\0\0\0",4));
    query(17); assert(sent_count==1 && sent[0].port==40001);
    assert(!memcmp(sent[0].ip,"\xc0\xa8\x07\x15",4));
    assert(proto_rx_feed(&rx,sent[0].data,sent[0].len,&packet) && packet.cmd==RESP_VERSION && packet.seq==17);
    peer_ip=0x1607A8C0u;peer_port=40002;query(18);
    assert(sent_count==2 && sent[1].ip[3]==22 && sent[1].port==40002);
    puts("PASS: first reply and a second peer use actual UDP callback source; no stack reentry");

    pending_len=0;
    for(i=0;i<16;i++)pending_len+=proto_build(pending+pending_len,CMD_GET_VERSION,(uint8_t)i,0,NULL,0);
    poll(); for(i=0;i<12;i++)poll();
    assert(sent_count==18 && g_link_eth.tx_drop==0);
    for(i=0;i<16;i++){
        memset(&rx,0,sizeof(rx));assert(proto_rx_feed(&rx,sent[i+2].data,sent[i+2].len,&packet));
        assert(packet.seq==i && packet.cmd==RESP_VERSION);
    }
    puts("PASS: 16 coalesced UDP queries survive a two-descriptor TX budget");

    fail_send=1;dispatch_async_event(EVT_WATCHDOG,0);poll();assert(sent_count==18);
    fail_send=0;poll();assert(sent_count==19);
    puts("PASS: asynchronous sends are deferred and retried outside WCHNET");

    fail_send=1;dispatch_async_event(EVT_WATCHDOG,0);poll();
    for(i=0;i<101;i++)state_tick_1ms();poll();assert(g_link_eth.tx_drop==1);
    fail_send=0;query(55);assert(sent_count==20);
    puts("PASS: permanent TX failure expires without blocking later requests");

    {uint8_t config[14]={192,168,7,3,192,168,7,1,255,255,255,0,0xe2,0x45};
     pending_len=proto_build(pending,CMD_SET_NET,99,0,config,14);poll();dispatch_task();assert(eth_priority==8);}
    puts("PASS: network reconfiguration executes after receive callback returns");
    {int before=sent_count;receive_burst=4;poll();assert(sent_count==before+2);
     poll();assert(sent_count==before+4);}
    puts("PASS: an RX burst is bounded to two datagrams per service without losing remaining packets");
    {
        int before=sent_count;
        pending_len=proto_build(pending,CMD_GET_NETWORK,123,0,NULL,0);poll();
        memset(&rx,0,sizeof(rx));assert(sent_count==before+1);
        assert(proto_rx_feed(&rx,sent[before].data,sent[before].len,&packet));
        assert(packet.cmd==RESP_NETWORK && packet.len==17 && packet.payload[0]==1 && packet.payload[16]==123);
        assert(packet.payload[4]==3 && proto_get_u16(packet.payload+13)==17890 && packet.payload[15]==3);
        puts("PASS: current network readback over the real UDP callback includes the request echo and active link flags");
    }
    socket_fail=1;link_eth_init();assert(!g_link_eth.up);
    assert(!link_get(LINK_ETH)->up);
    puts("PASS: socket creation failure never advertises a usable link");
    {
        uint8_t ip[4]={192,168,7,8},gw[4]={192,168,7,1},mask[4]={255,255,255,0};
        socket_fail=0;link_eth_reconfigure(ip,gw,mask,17892);
        assert(g_link_eth.up && link_get(LINK_ETH)->up);
        query(124);assert(sent[sent_count-1].port==peer_port);
        puts("PASS: reconfiguration recovery publishes current link availability to the shared link table");
    }
    return 0;
}

#include "gamepad.h"
static uint8_t mock_gp_config[GP_CONFIG_BYTES];
uint8_t dev_hid_gamepad_set(const uint8_t *c,uint16_t n){return gp_decode(c,n,mock_gp_config);}
void dev_hid_gamepad_get(uint8_t c[GP_CONFIG_BYTES]){if(!mock_gp_config[0])gp_defaults(mock_gp_config);memcpy(c,mock_gp_config,GP_CONFIG_BYTES);}

uint8_t dev_hid_gamepad_response_set(const uint8_t *p,uint16_t n){return n==GP_RESPONSE_BYTES && gp_response_set(mock_gp_config,1,p);}
uint8_t dev_hid_gamepad_delay_set(const uint8_t *p,uint16_t n){if(n!=2u||proto_get_u16(p)>5000u)return 0;if(!mock_gp_config[0])gp_defaults(mock_gp_config);for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)memcpy(mock_gp_config+GP_SWAP_DELAY+2*i,p,2);return 1;}
uint8_t dev_hid_gamepad_controls_set(const uint8_t *p,uint16_t n){if(n!=GP_CONTROLS_BYTES||!gp_controls_valid(p))return 0;if(!mock_gp_config[0])gp_defaults(mock_gp_config);memcpy(mock_gp_config+GP_CONTROLS,p,n);return 1;}
uint8_t dev_hid_gamepad_delays_set(const uint8_t *p,uint16_t n){if(n!=GP_SWAP_DELAY_BYTES||!gp_switch_delays_valid(p))return 0;if(!mock_gp_config[0])gp_defaults(mock_gp_config);memcpy(mock_gp_config+GP_SWAP_DELAY,p,n);return 1;}
uint8_t dev_hid_gamepad_inputs_set(const uint8_t *p,uint16_t n){if(n!=GP_INPUT_EXTENSION_BYTES || !gp_input_extension_valid(p))return 0;if(!mock_gp_config[0])gp_defaults(mock_gp_config);memcpy(mock_gp_config+GP_SWITCH_INPUTS,p,n);return 1;}
