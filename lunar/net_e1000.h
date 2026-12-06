#ifndef NET_E1000_H
#define NET_E1000_H

#ifndef UINT8_MAX
typedef unsigned char uint8_t;
#endif

/*
 * Polled DHCP-only driver for QEMU's Intel e1000 (8086:100E/100F).
 * Requires x86 port I/O, identity-mapped RAM and MMIO below 4 GiB.
 *
 * init() returns 1 when the adapter was initialized (DHCP may still be
 * pending), or 0 when no supported adapter could be initialized. Call poll()
 * regularly to receive DHCP replies and advance the DHCP exchange.
 */
int net_e1000_init(void);
void net_e1000_poll(void);
int net_e1000_has_lease(void);
void net_e1000_get_ipv4(uint8_t out[4]);

/* Returns 1 when the initialized adapter reports link-up, otherwise 0. */
int net_e1000_link_up(void);

#endif
