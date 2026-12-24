#include "host_hid.h"
#include "clone_source.h"
#include "usb/usb_host_config.h"
#include <assert.h>
#include <stdio.h>
HOST_CTL HostCtl[5];
int main(void)
{
 unsigned i;clone_source_reset();host_hid_poll_reset();
 clone_source_begin(1,2);clone_source_begin(2,1);
 HostCtl[1].Interface[0].InEndpInterval[0]=1;
 HostCtl[2].Interface[0].InEndpInterval[0]=1;
 assert(!host_hid_poll_due(1,0,0));
 for(i=1;i<=80;i++){
  host_hid_poll_tick();assert(host_hid_poll_due(1,0,0));assert(!host_hid_poll_due(1,0,0));
  assert(host_hid_poll_due(2,0,0)==(i%8u==0));
 }
 HostCtl[1].Interface[0].InEndpInterval[0]=16;host_hid_poll_reset();
 for(i=1;i<=32768;i++){host_hid_poll_tick();assert(host_hid_poll_due(1,0,0)==(i==32768));}
 assert(!host_hid_poll_due(255,0,0));
 host_hid_poll_reset();
 for(i=0;i<8;i++)host_hid_poll_tick();
 assert(host_hid_poll_blocked(2,0,0));assert(!host_hid_poll_blocked(2,0,0));
 assert(host_hid_poll_due(2,0,0));assert(!host_hid_poll_due(2,0,0));
 {
  unsigned ticks,iface,polls[6]={0};
  clone_source_begin(2,1);host_hid_poll_reset();
  for(iface=0;iface<6;iface++)HostCtl[2].Interface[iface].InEndpInterval[0]=1;
  for(ticks=0;ticks<8000;ticks++){
   host_hid_poll_tick();for(iface=0;iface<6;iface++)polls[iface]+=host_hid_poll_due(2,iface,0);
  }
  for(iface=0;iface<6;iface++)assert(polls[iface]==1000);
  assert(!host_hid_poll_due(2,6,0));
  puts("PASS: all six FS interfaces retain independent 1kHz scheduling; seventh slot rejected");
 }
 /* Only the confirmed C54D FS mouse endpoint gets the 10ms -> 1ms quirk. */
 {
  clone_source_t *s=clone_source_edit(1);
  clone_source_begin(1,1);s->data.dev_desc[0]=18;s->data.dev_desc[8]=0x6D;s->data.dev_desc[9]=4;
  s->data.dev_desc[10]=0x4D;s->data.dev_desc[11]=0xC5;
  HostCtl[1].Interface[0].Type=DEC_MOUSE;HostCtl[1].Interface[0].InEndpAddr[0]=1;
  HostCtl[1].Interface[0].InEndpType[0]=3;HostCtl[1].Interface[0].InEndpInterval[0]=10;
  HostCtl[1].Interface[1].InEndpInterval[0]=10;
  assert(host_hid_poll_period_us(1,0,0)==1000 && host_hid_poll_period_us(1,1,0)==10000);
  host_hid_poll_reset();
  for(i=1;i<=80;i++){host_hid_poll_tick();assert(host_hid_poll_due(1,0,0)==(i%8u==0));}
  s->data.dev_desc[10]=0x4E;assert(host_hid_poll_period_us(1,0,0)==10000);
  s->data.dev_desc[10]=0x4D;HostCtl[1].Interface[0].InEndpAddr[0]=2;
  assert(host_hid_poll_period_us(1,0,0)==10000);
  HostCtl[1].Interface[0].InEndpAddr[0]=1;s->speed=0;assert(host_hid_poll_period_us(1,0,0)==10000);
  s->speed=2;HostCtl[1].Interface[0].InEndpInterval[0]=1;assert(host_hid_poll_period_us(1,0,0)==125);
 }
 puts("PASS: HS 8 kHz, FS 1 kHz, C54D scoped quirk, auxiliary/other-device intervals preserved");return 0;
}
