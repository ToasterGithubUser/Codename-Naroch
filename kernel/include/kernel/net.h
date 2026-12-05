#ifndef _KERNEL_NET_H
#define _KERNEL_NET_H

#include <stdint.h>

/* Device-independent IPv4/UDP networking API and packet diagnostics. */
#define NET_UDP_MAX_PAYLOAD 256

/* IPv4 endpoint and payload returned by or submitted to the UDP API. */
typedef struct {
    uint32_t source_ip;
    uint16_t source_port;
    uint16_t destination_port;
    uint16_t length;
    uint8_t payload[NET_UDP_MAX_PAYLOAD];
} net_udp_packet_t;

void net_init(void);
void net_poll(void);
int net_is_available(void);
const char* net_driver_name(void);
const uint8_t* net_mac_address(void);
uint32_t net_ipv4_address(void);
/* Counters for driver activity and dropped incoming UDP datagrams. */
uint32_t net_received_frame_count(void);
uint32_t net_arp_cache_count(void);
uint32_t net_udp_dropped_count(void);
/* Parse textual dotted-decimal IPv4 into the address representation used by net_udp_send. */
int net_parse_ipv4(const char* text, uint32_t* address);
int net_udp_send(uint32_t destination_ip, uint16_t destination_port,
                 const void* payload, uint16_t length);
/* Poll and copy one datagram into packet; payload length is in this structure. */
int net_udp_receive(net_udp_packet_t* packet);

#endif
