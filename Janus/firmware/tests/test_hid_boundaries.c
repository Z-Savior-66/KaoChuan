/* Independent bit-by-bit oracle: does not share the production byte assembly. */
#include "hid_report_map.h"
#include <stdio.h>
#include <string.h>

static uint32_t seed=0xA56C107u;
static uint32_t random_word(void){seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;}
static int32_t reference(const hid_field_t *field,const uint8_t *report,unsigned skip)
{
    uint32_t value=0;unsigned i;
    for(i=0;i<field->bit_size;i++)
    {
        unsigned bit=field->bit_offset+i;
        if(report[skip+(bit/8)]&(1u<<(bit%8)))value|=(uint32_t)1u<<i;
    }
    if(field->logical_min<0 && field->bit_size<32 && (value&((uint32_t)1u<<(field->bit_size-1))))
        value|=UINT32_MAX<<field->bit_size;
    return (int32_t)value;
}

int main(void)
{
    uint8_t report[32];hid_field_t field;unsigned offset,width,sign,skip,round,checks=0;
    memset(&field,0,sizeof(field));field.found=1;
    for(round=0;round<16;round++)
    {
        unsigned i;for(i=0;i<sizeof(report);i++)report[i]=(uint8_t)random_word();
        for(offset=0;offset<128;offset++)for(width=1;width<=32;width++)
        for(sign=0;sign<2;sign++)for(skip=0;skip<2;skip++)
        {
            unsigned need=skip+(offset+width+7)/8;
            int32_t actual,expected;
            field.bit_offset=(uint16_t)offset;field.bit_size=(uint8_t)width;field.logical_min=sign?-1:0;
            expected=reference(&field,report,skip);
            actual=hid_read_field(&field,report,(uint16_t)need,(uint8_t)skip);checks++;
            if(actual!=expected)
            {
                printf("FAIL offset=%u width=%u signed=%u skip=%u actual=%08x expected=%08x seed=%08x\n",
                       offset,width,sign,skip,(unsigned)actual,(unsigned)expected,seed);
                return 1;
            }
            if(hid_read_field(&field,report,(uint16_t)(need-1),(uint8_t)skip)!=0)
            {puts("FAIL truncated field accepted");return 1;}
        }
    }
    field.bit_size=0;if(hid_read_field(&field,report,sizeof(report),0)!=0)return 1;
    field.bit_size=33;if(hid_read_field(&field,report,sizeof(report),0)!=0)return 1;
    {
        const uint8_t invalid_id[]={0x05,1,0x09,2,0xA1,1,0x15,0x81,0x25,0x7F,
            0x75,8,0x95,2,0x09,0x30,0x09,0x31,0x81,6,0x84};
        hid_mouse_map_t map;
        if(hid_parse_mouse_map(invalid_id,sizeof(invalid_id),&map))
        {puts("FAIL zero-length Report ID accepted");return 1;}
        memset(&map,0,sizeof(map));map.valid=1;map.report_bits=8;
        map.x.found=1;map.x.bit_size=8;map.x.bit_offset=8;
        if(hid_mouse_build(&map,1,1,0,0,report,sizeof(report)))
        {puts("FAIL out-of-report field accepted for build");return 1;}
    }
    printf("PASS: %u independent field extraction cases, with truncation and invalid widths\n",checks);
    return 0;
}
