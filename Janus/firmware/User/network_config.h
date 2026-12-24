#ifndef JANUS_NETWORK_CONFIG_H
#define JANUS_NETWORK_CONFIG_H
#include <stdint.h>

/* Shared by firmware validation and the host encoder. Static LAN IPv4 only. */
static inline uint32_t janus_net_ipv4(const uint8_t p[4])
{ return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3]; }
static inline uint8_t janus_net_unicast(const uint8_t p[4])
{ return (uint8_t)(p[0]>0u && p[0]<224u && p[0]!=127u); }
static inline uint8_t janus_network_valid(const uint8_t ip[4], const uint8_t gw[4],
                                         const uint8_t mask[4], uint16_t port)
{
    uint32_t address=janus_net_ipv4(ip), gateway=janus_net_ipv4(gw);
    uint32_t netmask=janus_net_ipv4(mask), hosts=~netmask;
    /* Contiguous /1 through /30; exclude network and broadcast addresses. */
    if(!port || !janus_net_unicast(ip) || !netmask || hosts<3u || (hosts&(hosts+1u)))return 0u;
    if(!(address&hosts) || (address&hosts)==hosts)return 0u;
    if(gateway && (!janus_net_unicast(gw) || (gateway&netmask)!=(address&netmask) ||
       !(gateway&hosts) || (gateway&hosts)==hosts || gateway==address))return 0u;
    return 1u;
}
#endif
