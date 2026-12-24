#include "host_hid.h"
#include "usb/usb_host_config.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "customer_rog_1ace_fixture.h"
HOST_CTL HostCtl[5];
int main(void)
{
 uint8_t cfg[]={9,2,50,0,2,1,0,0x80,50,
 9,4,3,0,1,3,0,0,0,9,0x21,0x11,1,0,1,0x22,0,1,7,5,0x83,3,64,0,1,
 9,4,7,0,1,0xFF,0,0,0,7,5,5,3,64,0,1};
 assert(sizeof(cfg)==50);assert(host_hid_parse_config(1,cfg,50)==0);
 assert(HostCtl[1].InterfaceNum==2 && HostCtl[1].Interface[0].HidDescLen==256);
 assert(HostCtl[1].Interface[0].InEndpAddr[0]==3 && HostCtl[1].Interface[1].OutEndpAddr[0]==5);
 assert(HostCtl[1].Interface[1].OutEndpSize[0]==64);
 assert(host_hid_parse_config(1,cfg,49)!=0);cfg[49]=0;
 assert(host_hid_parse_config(1,cfg,50)==0);cfg[27]=0;
 assert(host_hid_parse_config(1,cfg,50)!=0 && HostCtl[1].InterfaceNum==0);
 cfg[27]=7;cfg[12]=1;assert(host_hid_parse_config(1,cfg,50)!=0);
 assert(host_hid_parse_config(255,cfg,50)!=0);
 {
  uint8_t expanded[191];unsigned n=sizeof(customer_rog_1ace_config);
  const uint8_t sixth[]={9,4,9,0,1,3,0,0,0,9,0x21,0x11,1,0,1,0x22,32,0,7,5,0x87,3,64,0,1};
  HOST_CTL saved;
  assert(DEF_INTERFACE_NUM_MAX==6);
  assert(host_hid_parse_config(1,customer_rog_1ace_config,n)==ERR_SUCCESS);
  assert(HostCtl[1].InterfaceNum==5);
  assert(HostCtl[1].Interface[1].Type==DEC_MOUSE && HostCtl[1].Interface[1].InEndpAddr[0]==2);
  assert(HostCtl[1].Interface[4].HidDescLen==327 && HostCtl[1].Interface[4].InEndpAddr[0]==6);
  saved=HostCtl[1];memcpy(expanded,customer_rog_1ace_config,n);memcpy(expanded+n,sixth,sizeof(sixth));n+=sizeof(sixth);
  expanded[2]=(uint8_t)n;expanded[3]=(uint8_t)(n>>8);expanded[4]=6;
  assert(host_hid_parse_config(2,expanded,n)==ERR_SUCCESS && HostCtl[2].InterfaceNum==6);
  assert(HostCtl[2].Interface[5].InEndpAddr[0]==7 && HostCtl[2].Interface[5].HidDescLen==32);
  memcpy(expanded+n,sixth,sizeof(sixth));expanded[n+2]=10;expanded[n+20]=0x88;n+=sizeof(sixth);
  expanded[2]=(uint8_t)n;expanded[3]=(uint8_t)(n>>8);expanded[4]=7;
  assert(host_hid_parse_config(2,expanded,n)==ERR_USB_UNSUPPORT && !HostCtl[2].InterfaceNum);
  assert(!memcmp(&saved,&HostCtl[1],sizeof(saved)));
  puts("PASS: actual 0B05:1ACE five-interface configuration, sixth interface accepted, seventh rejected without corrupting another device");
 }
 puts("PASS: actual endpoint addresses, vendor interfaces, 16-bit report lengths, truncation, malformed and alternate rejection");return 0;
}
