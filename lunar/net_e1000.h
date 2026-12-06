#ifndef NET_E1000_H
#define NET_E1000_H

/*
 * Polled DHCP-only driver for Intel e1000 adapters (8086:100E/100F),
 * including QEMU and VMware's e1000 emulation.
 * Requires x86 port I/O, identity-mapped RAM and MMIO below 4 GiB.
 *
 * init() returns 1 when the adapter was initialized (DHCP may still be
 * pending), or 0 when no supported adapter could be initialized. It starts
 * DHCP discovery. Call poll() regularly to receive replies and advance DHCP.
 */
int net_e1000_init(void);
void net_e1000_poll(void);

/* Returns nonzero only after a DHCP ACK has supplied a lease. */
int net_e1000_has_lease(void);

/* Copies the leased address; writes 0.0.0.0 when no lease is available. */
void net_e1000_get_ipv4(unsigned char out[4]);

/* Returns 1 when the initialized adapter reports link-up, otherwise 0. */
int net_e1000_link_up(void);

#endif
