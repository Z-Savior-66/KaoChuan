#include "gamepad.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
static int16_t axis(const uint8_t *p){return (int16_t)(p[0]|((uint16_t)p[1]<<8));}
static void legacy_defaults(uint8_t *c){gp_defaults(c);c[GP_MOUSE_SMOOTH]=0;}
int main(void)
{
    uint8_t c[GP_CONFIG_BYTES],report[20],device[18],config[49],control[64];
    gp_input_t input={0};gp_mapper_t mapper={0};unsigned i,enabled=0;
    legacy_defaults(c);assert(gp_valid(c,sizeof(c)));assert(!gp_valid(c,sizeof(c)-1));
    for(i=0;i<gp_profile_count();i++){
        const gp_profile_t *p=gp_profile((uint16_t)i);assert(p && p->brand && p->model && p->vid && p->pid);
        c[1]=(uint8_t)i;c[2]=(uint8_t)(i>>8);
        assert(gp_valid(c,sizeof(c))==(p->protocol==1));if(p->protocol!=1)continue;enabled++;
        gp_descriptors((uint16_t)i,device,config);
        assert(device[0]==18 && device[4]==0xFF && device[8]==(uint8_t)p->vid && device[9]==p->vid>>8);
        assert(device[10]==(uint8_t)p->pid && device[11]==p->pid>>8);
        assert(config[2]==49 && config[4]==1 && config[14]==0xFF && config[15]==0x5D);
        assert(config[37]==0x81 && config[44]==2 && config[39]==32 && config[46]==32);
    }
    assert(enabled>4);legacy_defaults(c);
    gp_map(&mapper,c,&input,1,report);assert(report[1]==20);for(i=2;i<20;i++)assert(!report[i]);
    input.keys[0]=0x1A;input.keys[1]=7;input.mouse=3;
    gp_map(&mapper,c,&input,2,report);assert(axis(report+6)==23170 && axis(report+8)==23170);
    assert(report[4]==255 && report[5]==255);
    input.keys[2]=4;input.keys[3]=0x16;gp_map(&mapper,c,&input,3,report);
    assert(!axis(report+6) && !axis(report+8)); /* Opposing directions cancel. */
    memset(&input,0,sizeof(input));input.keys[0]=0x1A;input.modifiers=4;c[GP_WALK_KEY]=0xe2;
    gp_map(&mapper,c,&input,4,report);assert(axis(report+8)>14000 && axis(report+8)<15000);
    memset(&input,0,sizeof(input));input.dx=1;input.dy=1;gp_map(&mapper,c,&input,5,report);
    assert(axis(report+10)>0 && axis(report+12)<0);
    memset(&input,0,sizeof(input));gp_map(&mapper,c,&input,6,report);assert(!axis(report+10) && !axis(report+12));
    input.dx=0x7FFFFFFF;input.dy=(int32_t)0x80000000u;gp_map(&mapper,c,&input,7,report);
    assert(axis(report+10)>23000 && axis(report+12)>23000); /* Saturation stays radial. */
    memset(&input,0,sizeof(input));input.keys[0]=0x08;gp_map(&mapper,c,&input,8,report);assert(report[3]&0x40);
    input.keys[0]=0x2C;gp_map(&mapper,c,&input,9,report);assert(report[3]&0x10);
    memset(&input,0,sizeof(input));gp_map(&mapper,c,&input,10,report);assert(!report[2] && !report[3]);
    c[GP_RETURN_MS]=3;input.dx=10;gp_map(&mapper,c,&input,11,report);memset(&input,0,sizeof(input));
    gp_map(&mapper,c,&input,12,report);assert(axis(report+10)>0);gp_map(&mapper,c,&input,14,report);assert(!axis(report+10));
    legacy_defaults(c);c[44]^=1;assert(!gp_valid(c,sizeof(c)));legacy_defaults(c);c[GP_FORWARD]=1;assert(!gp_valid(c,sizeof(c)));legacy_defaults(c);
    c[GP_DEADZONE]=101;assert(!gp_valid(c,sizeof(c)));legacy_defaults(c);c[55]=2;assert(!gp_valid(c,sizeof(c)));
    {const uint8_t s[8]={0xC0,0x20,0,0,4,0,40,0};assert(gp_control(s,control,sizeof(control))==40);
     assert(!memcmp(control+18,"XUSB10",6));assert(gp_control(s,control,39)==0);}
    {const uint8_t header[8]={0xC0,0x20,0,0,4,0,16,0};
     memset(control,0xA5,sizeof(control));assert(gp_control(header,control,16)==16);
     assert(control[0]==40 && control[6]==4 && control[16]==0xA5);}
    {const uint8_t auth[8]={0xC0,0x81,0,0,0,0,8,0};assert(!gp_control(auth,control,sizeof(control)));}
    printf("PASS: %u model records, %u generated XUSB templates; controls, descriptor consistency, mapping, release and overflow\n",gp_profile_count(),enabled);
    return 0;
}
