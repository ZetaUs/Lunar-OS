#include "net_e1000.h"

typedef unsigned char net_e1000_u8;
typedef unsigned short net_e1000_u16;
typedef unsigned int net_e1000_u32;
typedef unsigned long long net_e1000_u64;

#define NET_E1000_VENDOR_ID       0x8086U
#define NET_E1000_DEVICE_82540EM  0x100EU
#define NET_E1000_DEVICE_82545EM  0x100FU

#define NET_E1000_PCI_ADDR_PORT   0x0CF8U

#define NET_E1000_REG_CTRL        0x0000U
#define NET_E1000_REG_STATUS      0x0008U
#define NET_E1000_REG_EERD        0x0014U
#define NET_E1000_REG_IMC         0x00D8U
#define NET_E1000_REG_RCTL        0x0100U
#define NET_E1000_REG_TCTL        0x0400U
#define NET_E1000_REG_TIPG        0x0410U
#define NET_E1000_REG_RDBAL       0x2800U
#define NET_E1000_REG_RDBAH       0x2804U
#define NET_E1000_REG_RDLEN       0x2808U
#define NET_E1000_REG_RDH         0x2810U
#define NET_E1000_REG_RDT         0x2818U
#define NET_E1000_REG_TDBAL       0x3800U
#define NET_E1000_REG_TDBAH       0x3804U
#define NET_E1000_REG_TDLEN       0x3808U
#define NET_E1000_REG_TDH         0x3810U
#define NET_E1000_REG_TDT         0x3818U
#define NET_E1000_REG_RAL         0x5400U
#define NET_E1000_REG_RAH         0x5404U

#define NET_E1000_MMIO_REQUIRED   0x6000U
#define NET_E1000_RING_COUNT      16U
#define NET_E1000_BUFFER_SIZE     2048U
#define NET_E1000_FRAME_MAX       1518U
#define NET_E1000_DHCP_RETRY      1000000U
#define NET_E1000_TIMEOUT         1000000U
#define NET_E1000_DHCP_XID        0x4C554E41U
#define NET_E1000_U32_MAX         0xFFFFFFFFU
#define NET_E1000_CTRL_SLU        (1U << 6)

#define NET_E1000_DHCP_DISCOVER   1U
#define NET_E1000_DHCP_OFFER      2U
#define NET_E1000_DHCP_REQUEST    3U
#define NET_E1000_DHCP_ACK        5U
#define NET_E1000_DHCP_NAK        6U

struct net_e1000_rx_desc {
    net_e1000_u64 address;
    net_e1000_u16 length;
    net_e1000_u16 checksum;
    net_e1000_u8 status;
    net_e1000_u8 errors;
    net_e1000_u16 special;
};

struct net_e1000_tx_desc {
    net_e1000_u64 address;
    net_e1000_u16 length;
    net_e1000_u8 checksum_offset;
    net_e1000_u8 command;
    net_e1000_u8 status;
    net_e1000_u8 checksum_start;
    net_e1000_u16 special;
};

static volatile net_e1000_u32 *net_e1000_registers;
static struct net_e1000_rx_desc net_e1000_rx_ring[NET_E1000_RING_COUNT]
    __attribute__((aligned(16)));
static struct net_e1000_tx_desc net_e1000_tx_ring[NET_E1000_RING_COUNT]
    __attribute__((aligned(16)));
static net_e1000_u8 net_e1000_rx_buffers[NET_E1000_RING_COUNT]
    [NET_E1000_BUFFER_SIZE] __attribute__((aligned(16)));
static net_e1000_u8 net_e1000_tx_buffers[NET_E1000_RING_COUNT]
    [NET_E1000_BUFFER_SIZE] __attribute__((aligned(16)));
static net_e1000_u8 net_e1000_mac[6];
static net_e1000_u8 net_e1000_ipv4[4];
static net_e1000_u8 net_e1000_subnet[4];
static net_e1000_u8 net_e1000_router[4];
static net_e1000_u8 net_e1000_dns[4];
static net_e1000_u8 net_e1000_offer_ip[4];
static net_e1000_u8 net_e1000_offer_subnet[4];
static net_e1000_u8 net_e1000_offer_router[4];
static net_e1000_u8 net_e1000_offer_dns[4];
static net_e1000_u32 net_e1000_offer_server;
static net_e1000_u32 net_e1000_retry_ticks;
static net_e1000_u32 net_e1000_retry_interval;
static net_e1000_u32 net_e1000_rx_index;
static net_e1000_u32 net_e1000_tx_index;
static net_e1000_u8 net_e1000_dhcp_state;
static int net_e1000_initialized;
static int net_e1000_lease;

static inline void net_e1000_outl(net_e1000_u16 port, net_e1000_u32 value)
{
    __asm__ __volatile__("outl %0, %w1" : : "a"(value), "Nd"(port));
}

static inline net_e1000_u16 net_e1000_inw(net_e1000_u16 port)
{
    net_e1000_u16 value;
    __asm__ __volatile__("inw %w1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void net_e1000_outw(net_e1000_u16 port, net_e1000_u16 value)
{
    __asm__ __volatile__("outw %0, %w1" : : "a"(value), "Nd"(port));
}

static inline net_e1000_u32 net_e1000_inl(net_e1000_u16 port)
{
    net_e1000_u32 value;
    __asm__ __volatile__("inl %w1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static net_e1000_u32 net_e1000_pci_read(net_e1000_u8 bus,
                                         net_e1000_u8 device,
                                         net_e1000_u8 function,
                                         net_e1000_u8 offset)
{
    net_e1000_u32 address = 0x80000000U |
        ((net_e1000_u32)bus << 16) |
        ((net_e1000_u32)device << 11) |
        ((net_e1000_u32)function << 8) |
        ((net_e1000_u32)offset & 0xFCU);
    net_e1000_outl(NET_E1000_PCI_ADDR_PORT, address);
    return net_e1000_inl(0x0CFCU);
}

static void net_e1000_pci_write_command(net_e1000_u8 bus,
                                         net_e1000_u8 device,
                                         net_e1000_u8 function,
                                         net_e1000_u16 command)
{
    net_e1000_u32 address = 0x80000000U |
        ((net_e1000_u32)bus << 16) |
        ((net_e1000_u32)device << 11) |
        ((net_e1000_u32)function << 8) | 0x04U;
    net_e1000_outl(NET_E1000_PCI_ADDR_PORT, address);
    net_e1000_outw(0x0CFCU, command);
}

static int net_e1000_find_device(void)
{
    net_e1000_u32 bus;
    net_e1000_u32 device;
    net_e1000_u32 function;

    for (bus = 0; bus < 256U; ++bus) {
        for (device = 0; device < 32U; ++device) {
            net_e1000_u32 first = net_e1000_pci_read(
                (net_e1000_u8)bus, (net_e1000_u8)device, 0, 0);
            if ((first & 0xFFFFU) == 0xFFFFU)
                continue;

            for (function = 0; function < 8U; ++function) {
                net_e1000_u32 id = function == 0U
                    ? first
                    : net_e1000_pci_read((net_e1000_u8)bus,
                                         (net_e1000_u8)device,
                                         (net_e1000_u8)function, 0);
                net_e1000_u32 vendor = id & 0xFFFFU;
                net_e1000_u32 product = id >> 16;
                net_e1000_u32 bar0;
                net_e1000_u64 base;
                net_e1000_u32 bar_type;
                net_e1000_u16 command;

                if (vendor != NET_E1000_VENDOR_ID ||
                    (product != NET_E1000_DEVICE_82540EM &&
                     product != NET_E1000_DEVICE_82545EM))
                    continue;

                bar0 = net_e1000_pci_read((net_e1000_u8)bus,
                                          (net_e1000_u8)device,
                                          (net_e1000_u8)function, 0x10U);
                if (bar0 & 1U)
                    continue;
                bar_type = (bar0 >> 1) & 3U;
                if (bar_type != 0U && bar_type != 2U)
                    continue;
                base = (net_e1000_u64)(bar0 & 0xFFFFFFF0U);
                if (bar_type == 2U) {
                    net_e1000_u32 high = net_e1000_pci_read(
                        (net_e1000_u8)bus, (net_e1000_u8)device,
                        (net_e1000_u8)function, 0x14U);
                    base |= (net_e1000_u64)high << 32;
                }
                if (base == 0U || base >= 0x100000000ULL ||
                    base + NET_E1000_MMIO_REQUIRED > 0x100000000ULL)
                    continue;

                command = (net_e1000_u16)net_e1000_pci_read(
                    (net_e1000_u8)bus, (net_e1000_u8)device,
                    (net_e1000_u8)function, 0x04U);
                command |= (1U << 1) | (1U << 2);
                net_e1000_pci_write_command((net_e1000_u8)bus,
                                            (net_e1000_u8)device,
                                            (net_e1000_u8)function,
                                            command);
                net_e1000_registers =
                    (volatile net_e1000_u32 *)(net_e1000_u64)base;
                return 1;
            }
        }
    }
    return 0;
}

static inline net_e1000_u32 net_e1000_read_reg(net_e1000_u32 offset)
{
    return net_e1000_registers[offset >> 2];
}

static inline void net_e1000_write_reg(net_e1000_u32 offset,
                                        net_e1000_u32 value)
{
    net_e1000_registers[offset >> 2] = value;
}

static int net_e1000_mac_is_valid(const net_e1000_u8 mac[6])
{
    net_e1000_u32 i;
    net_e1000_u8 nonzero = 0;
    for (i = 0; i < 6U; ++i)
        nonzero |= mac[i];
    return nonzero != 0U && (mac[0] & 1U) == 0U;
}

static int net_e1000_read_eeprom_word(net_e1000_u32 address,
                                      net_e1000_u16 *word)
{
    net_e1000_u32 i;
    net_e1000_write_reg(NET_E1000_REG_EERD, 1U | (address << 8));
    for (i = 0; i < NET_E1000_TIMEOUT; ++i) {
        net_e1000_u32 value = net_e1000_read_reg(NET_E1000_REG_EERD);
        if (value & (1U << 4)) {
            *word = (net_e1000_u16)(value >> 16);
            return 1;
        }
    }
    return 0;
}

static int net_e1000_read_mac(void)
{
    net_e1000_u32 low = net_e1000_read_reg(NET_E1000_REG_RAL);
    net_e1000_u32 high = net_e1000_read_reg(NET_E1000_REG_RAH);
    net_e1000_u32 i;

    net_e1000_mac[0] = (net_e1000_u8)low;
    net_e1000_mac[1] = (net_e1000_u8)(low >> 8);
    net_e1000_mac[2] = (net_e1000_u8)(low >> 16);
    net_e1000_mac[3] = (net_e1000_u8)(low >> 24);
    net_e1000_mac[4] = (net_e1000_u8)high;
    net_e1000_mac[5] = (net_e1000_u8)(high >> 8);
    if (net_e1000_mac_is_valid(net_e1000_mac))
        return 1;

    for (i = 0; i < 3U; ++i) {
        net_e1000_u16 word;
        if (!net_e1000_read_eeprom_word(i, &word))
            return 0;
        net_e1000_mac[i * 2U] = (net_e1000_u8)word;
        net_e1000_mac[i * 2U + 1U] = (net_e1000_u8)(word >> 8);
    }
    return net_e1000_mac_is_valid(net_e1000_mac);
}

static int net_e1000_setup_rings(void)
{
    net_e1000_u32 i;
    net_e1000_u64 rx_address =
        (net_e1000_u64)&net_e1000_rx_ring[0];
    net_e1000_u64 tx_address =
        (net_e1000_u64)&net_e1000_tx_ring[0];

    if (rx_address >= 0x100000000ULL || tx_address >= 0x100000000ULL)
        return 0;

    for (i = 0; i < NET_E1000_RING_COUNT; ++i) {
        net_e1000_u64 rx_buffer =
            (net_e1000_u64)&net_e1000_rx_buffers[i][0];
        net_e1000_u64 tx_buffer =
            (net_e1000_u64)&net_e1000_tx_buffers[i][0];
        if (rx_buffer >= 0x100000000ULL || tx_buffer >= 0x100000000ULL)
            return 0;

        net_e1000_rx_ring[i].address = rx_buffer;
        net_e1000_rx_ring[i].length = 0;
        net_e1000_rx_ring[i].checksum = 0;
        net_e1000_rx_ring[i].status = 0;
        net_e1000_rx_ring[i].errors = 0;
        net_e1000_rx_ring[i].special = 0;

        net_e1000_tx_ring[i].address = tx_buffer;
        net_e1000_tx_ring[i].length = 0;
        net_e1000_tx_ring[i].checksum_offset = 0;
        net_e1000_tx_ring[i].command = 0;
        net_e1000_tx_ring[i].status = 1U;
        net_e1000_tx_ring[i].checksum_start = 0;
        net_e1000_tx_ring[i].special = 0;
    }

    net_e1000_write_reg(NET_E1000_REG_RDBAL, (net_e1000_u32)rx_address);
    net_e1000_write_reg(NET_E1000_REG_RDBAH, (net_e1000_u32)(rx_address >> 32));
    net_e1000_write_reg(NET_E1000_REG_RDLEN,
                        NET_E1000_RING_COUNT * sizeof(struct net_e1000_rx_desc));
    net_e1000_write_reg(NET_E1000_REG_RDH, 0);
    net_e1000_write_reg(NET_E1000_REG_RDT, NET_E1000_RING_COUNT - 1U);

    net_e1000_write_reg(NET_E1000_REG_TDBAL, (net_e1000_u32)tx_address);
    net_e1000_write_reg(NET_E1000_REG_TDBAH, (net_e1000_u32)(tx_address >> 32));
    net_e1000_write_reg(NET_E1000_REG_TDLEN,
                        NET_E1000_RING_COUNT * sizeof(struct net_e1000_tx_desc));
    net_e1000_write_reg(NET_E1000_REG_TDH, 0);
    net_e1000_write_reg(NET_E1000_REG_TDT, 0);
    net_e1000_rx_index = 0;
    net_e1000_tx_index = 0;
    return 1;
}

static void net_e1000_put_be16(net_e1000_u8 *out, net_e1000_u16 value)
{
    out[0] = (net_e1000_u8)(value >> 8);
    out[1] = (net_e1000_u8)value;
}

static void net_e1000_put_be32(net_e1000_u8 *out, net_e1000_u32 value)
{
    out[0] = (net_e1000_u8)(value >> 24);
    out[1] = (net_e1000_u8)(value >> 16);
    out[2] = (net_e1000_u8)(value >> 8);
    out[3] = (net_e1000_u8)value;
}

static net_e1000_u16 net_e1000_get_be16(const net_e1000_u8 *in)
{
    return (net_e1000_u16)(((net_e1000_u16)in[0] << 8) | in[1]);
}

static net_e1000_u32 net_e1000_get_be32(const net_e1000_u8 *in)
{
    return ((net_e1000_u32)in[0] << 24) |
           ((net_e1000_u32)in[1] << 16) |
           ((net_e1000_u32)in[2] << 8) |
           (net_e1000_u32)in[3];
}

static net_e1000_u16 net_e1000_checksum(const net_e1000_u8 *data,
                                         net_e1000_u32 length)
{
    net_e1000_u32 sum = 0;
    while (length >= 2U) {
        sum += ((net_e1000_u32)data[0] << 8) | data[1];
        data += 2;
        length -= 2U;
    }
    if (length)
        sum += (net_e1000_u32)data[0] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFFU) + (sum >> 16);
    return (net_e1000_u16)~sum;
}

static net_e1000_u32 net_e1000_checksum_add(net_e1000_u32 sum,
                                             const net_e1000_u8 *data,
                                             net_e1000_u32 length)
{
    while (length >= 2U) {
        sum += ((net_e1000_u32)data[0] << 8) | data[1];
        data += 2;
        length -= 2U;
    }
    if (length)
        sum += (net_e1000_u32)data[0] << 8;
    return sum;
}

static int net_e1000_udp_checksum_valid(const net_e1000_u8 *ip,
                                         const net_e1000_u8 *udp,
                                         net_e1000_u32 udp_length)
{
    net_e1000_u32 sum = 0;
    sum = net_e1000_checksum_add(sum, ip + 12, 8);
    sum += 17U;
    sum += udp_length;
    sum = net_e1000_checksum_add(sum, udp, udp_length);
    while (sum >> 16)
        sum = (sum & 0xFFFFU) + (sum >> 16);
    return (sum & 0xFFFFU) == 0xFFFFU;
}

static int net_e1000_send_frame(net_e1000_u32 frame_length)
{
    net_e1000_u32 i;
    volatile struct net_e1000_tx_desc *descriptor;
    if (frame_length > NET_E1000_BUFFER_SIZE ||
        frame_length > NET_E1000_FRAME_MAX)
        return 0;

    descriptor = &net_e1000_tx_ring[net_e1000_tx_index];
    for (i = 0; i < NET_E1000_TIMEOUT; ++i) {
        if (descriptor->status & 1U)
            break;
    }
    if (i == NET_E1000_TIMEOUT)
        return 0;

    descriptor->length = (net_e1000_u16)frame_length;
    descriptor->command = 0x0BU;
    descriptor->status = 0;
    __asm__ __volatile__("" : : : "memory");
    net_e1000_tx_index = (net_e1000_tx_index + 1U) % NET_E1000_RING_COUNT;
    net_e1000_write_reg(NET_E1000_REG_TDT, net_e1000_tx_index);

    for (i = 0; i < NET_E1000_TIMEOUT; ++i) {
        if (descriptor->status & 1U)
            return 1;
    }
    return 0;
}

static int net_e1000_send_dhcp(net_e1000_u8 message_type)
{
    net_e1000_u8 *frame = net_e1000_tx_buffers[net_e1000_tx_index];
    net_e1000_u8 *ip = frame + 14;
    net_e1000_u8 *udp = ip + 20;
    net_e1000_u8 *dhcp = udp + 8;
    net_e1000_u8 *options;
    net_e1000_u32 dhcp_length;
    net_e1000_u32 ip_length;
    net_e1000_u32 frame_length;
    net_e1000_u32 i;

    for (i = 0; i < 6U; ++i) {
        frame[i] = 0xFFU;
        frame[6U + i] = net_e1000_mac[i];
    }
    net_e1000_put_be16(frame + 12, 0x0800U);

    for (i = 0; i < 20U; ++i)
        ip[i] = 0;
    ip[0] = 0x45U;
    ip[8] = 64U;
    ip[9] = 17U;
    ip[16] = 255U;
    ip[17] = 255U;
    ip[18] = 255U;
    ip[19] = 255U;

    for (i = 0; i < 8U; ++i)
        udp[i] = 0;
    net_e1000_put_be16(udp, 68U);
    net_e1000_put_be16(udp + 2, 67U);

    for (i = 0; i < 240U; ++i)
        dhcp[i] = 0;
    dhcp[0] = 1U;
    dhcp[1] = 1U;
    dhcp[2] = 6U;
    net_e1000_put_be32(dhcp + 4, NET_E1000_DHCP_XID);
    dhcp[10] = 0x80U;
    for (i = 0; i < 6U; ++i)
        dhcp[28U + i] = net_e1000_mac[i];
    dhcp[236] = 99U;
    dhcp[237] = 130U;
    dhcp[238] = 83U;
    dhcp[239] = 99U;
    options = dhcp + 240;

    *options++ = 53U;
    *options++ = 1U;
    *options++ = message_type;
    if (message_type == NET_E1000_DHCP_REQUEST) {
        *options++ = 50U;
        *options++ = 4U;
        for (i = 0; i < 4U; ++i)
            *options++ = net_e1000_offer_ip[i];
        *options++ = 54U;
        *options++ = 4U;
        *options++ = (net_e1000_u8)(net_e1000_offer_server >> 24);
        *options++ = (net_e1000_u8)(net_e1000_offer_server >> 16);
        *options++ = (net_e1000_u8)(net_e1000_offer_server >> 8);
        *options++ = (net_e1000_u8)net_e1000_offer_server;
    }
    *options++ = 61U;
    *options++ = 7U;
    *options++ = 1U;
    for (i = 0; i < 6U; ++i)
        *options++ = net_e1000_mac[i];
    *options++ = 55U;
    *options++ = 5U;
    *options++ = 1U;
    *options++ = 3U;
    *options++ = 6U;
    *options++ = 15U;
    *options++ = 51U;
    *options++ = 255U;

    dhcp_length = (net_e1000_u32)(options - dhcp);
    ip_length = 20U + 8U + dhcp_length;
    frame_length = 14U + ip_length;
    net_e1000_put_be16(ip + 2, (net_e1000_u16)ip_length);
    net_e1000_put_be16(ip + 4, (net_e1000_u16)NET_E1000_DHCP_XID);
    net_e1000_put_be16(ip + 10, net_e1000_checksum(ip, 20U));
    net_e1000_put_be16(udp + 4, (net_e1000_u16)(8U + dhcp_length));
    return net_e1000_send_frame(frame_length);
}

static void net_e1000_restart_discovery(void)
{
    net_e1000_u32 i;
    net_e1000_lease = 0;
    for (i = 0; i < 4U; ++i) {
        net_e1000_offer_ip[i] = 0;
        net_e1000_offer_subnet[i] = 0;
        net_e1000_offer_router[i] = 0;
        net_e1000_offer_dns[i] = 0;
    }
    net_e1000_offer_server = 0;
    net_e1000_dhcp_state = NET_E1000_DHCP_DISCOVER;
    net_e1000_retry_ticks = 0;
    net_e1000_retry_interval = NET_E1000_DHCP_RETRY;
    net_e1000_send_dhcp(NET_E1000_DHCP_DISCOVER);
}

static void net_e1000_copy_option_ip(net_e1000_u8 destination[4],
                                      const net_e1000_u8 *value)
{
    destination[0] = value[0];
    destination[1] = value[1];
    destination[2] = value[2];
    destination[3] = value[3];
}

static int net_e1000_ip_is_valid(const net_e1000_u8 ip[4])
{
    return (ip[0] | ip[1] | ip[2] | ip[3]) != 0U &&
           (ip[0] != 255U || ip[1] != 255U ||
            ip[2] != 255U || ip[3] != 255U);
}

static void net_e1000_process_dhcp(const net_e1000_u8 *udp,
                                    net_e1000_u32 udp_length)
{
    const net_e1000_u8 *dhcp;
    const net_e1000_u8 *options;
    net_e1000_u32 dhcp_length;
    net_e1000_u32 offset;
    net_e1000_u32 server = 0;
    net_e1000_u8 message_type = 0;
    int has_end = 0;
    net_e1000_u8 offered_subnet[4] = {0, 0, 0, 0};
    net_e1000_u8 offered_router[4] = {0, 0, 0, 0};
    net_e1000_u8 offered_dns[4] = {0, 0, 0, 0};
    int has_server = 0;
    int has_subnet = 0;
    int has_router = 0;
    int has_dns = 0;

    if (udp_length < 8U + 240U)
        return;
    dhcp = udp + 8;
    dhcp_length = udp_length - 8U;
    if (dhcp[0] != 2U || dhcp[1] != 1U || dhcp[2] != 6U ||
        net_e1000_get_be32(dhcp + 4) != NET_E1000_DHCP_XID ||
        dhcp[236] != 99U || dhcp[237] != 130U ||
        dhcp[238] != 83U || dhcp[239] != 99U)
        return;
    for (offset = 0; offset < 6U; ++offset) {
        if (dhcp[28U + offset] != net_e1000_mac[offset])
            return;
    }

    options = dhcp + 240;
    offset = 0;
    while (offset < dhcp_length - 240U) {
        net_e1000_u8 code = options[offset++];
        net_e1000_u8 length;
        const net_e1000_u8 *value;
        if (code == 0U)
            continue;
        if (code == 255U) {
            has_end = 1;
            break;
        }
        if (offset >= dhcp_length - 240U)
            return;
        length = options[offset++];
        if ((net_e1000_u32)length > dhcp_length - 240U - offset)
            return;
        value = options + offset;
        if (code == 53U && length == 1U) {
            message_type = value[0];
        } else if (code == 54U && length == 4U) {
            server = net_e1000_get_be32(value);
            has_server = 1;
        } else if (code == 1U && length == 4U) {
            net_e1000_copy_option_ip(offered_subnet, value);
            has_subnet = 1;
        } else if (code == 3U && length >= 4U) {
            net_e1000_copy_option_ip(offered_router, value);
            has_router = 1;
        } else if (code == 6U && length >= 4U) {
            net_e1000_copy_option_ip(offered_dns, value);
            has_dns = 1;
        }
        offset += length;
    }
    if (!has_end)
        return;

    if (message_type == NET_E1000_DHCP_NAK) {
        if (net_e1000_dhcp_state == NET_E1000_DHCP_REQUEST &&
            has_server && server == net_e1000_offer_server)
            net_e1000_restart_discovery();
        return;
    }

    if (message_type == NET_E1000_DHCP_OFFER &&
        net_e1000_dhcp_state == NET_E1000_DHCP_DISCOVER &&
        has_server && server != 0U && net_e1000_ip_is_valid(dhcp + 16)) {
        net_e1000_copy_option_ip(net_e1000_offer_ip, dhcp + 16);
        net_e1000_offer_server = server;
        if (has_subnet)
            net_e1000_copy_option_ip(net_e1000_offer_subnet, offered_subnet);
        if (has_router)
            net_e1000_copy_option_ip(net_e1000_offer_router, offered_router);
        if (has_dns)
            net_e1000_copy_option_ip(net_e1000_offer_dns, offered_dns);
        net_e1000_dhcp_state = NET_E1000_DHCP_REQUEST;
        net_e1000_retry_ticks = 0;
        net_e1000_retry_interval = NET_E1000_DHCP_RETRY;
        net_e1000_send_dhcp(NET_E1000_DHCP_REQUEST);
        return;
    }

    if (message_type == NET_E1000_DHCP_ACK &&
        net_e1000_dhcp_state == NET_E1000_DHCP_REQUEST &&
        has_server && server == net_e1000_offer_server) {
        const net_e1000_u8 *address = net_e1000_ip_is_valid(dhcp + 16)
            ? dhcp + 16 : net_e1000_offer_ip;
        if (!net_e1000_ip_is_valid(address))
            return;
        net_e1000_copy_option_ip(net_e1000_ipv4, address);
        if (has_subnet)
            net_e1000_copy_option_ip(net_e1000_subnet, offered_subnet);
        else
            net_e1000_copy_option_ip(net_e1000_subnet,
                                     net_e1000_offer_subnet);
        if (has_router)
            net_e1000_copy_option_ip(net_e1000_router, offered_router);
        else
            net_e1000_copy_option_ip(net_e1000_router,
                                     net_e1000_offer_router);
        if (has_dns)
            net_e1000_copy_option_ip(net_e1000_dns, offered_dns);
        else
            net_e1000_copy_option_ip(net_e1000_dns, net_e1000_offer_dns);
        net_e1000_lease = 1;
        net_e1000_dhcp_state = NET_E1000_DHCP_ACK;
        net_e1000_retry_ticks = 0;
    }
}

static void net_e1000_process_frame(const net_e1000_u8 *frame,
                                     net_e1000_u32 frame_length)
{
    const net_e1000_u8 *ip;
    const net_e1000_u8 *udp;
    net_e1000_u32 ip_length;
    net_e1000_u32 ip_header_length;
    net_e1000_u32 udp_length;
    net_e1000_u16 fragment;

    if (frame_length < 14U || net_e1000_get_be16(frame + 12) != 0x0800U)
        return;
    ip = frame + 14;
    if (frame_length < 14U + 20U || (ip[0] >> 4) != 4U)
        return;
    ip_header_length = (ip[0] & 0x0FU) * 4U;
    if (ip_header_length < 20U || ip_header_length > 60U ||
        frame_length < 14U + ip_header_length)
        return;
    ip_length = net_e1000_get_be16(ip + 2);
    if (ip_length < ip_header_length + 8U ||
        ip_length > frame_length - 14U ||
        ip[9] != 17U ||
        net_e1000_checksum(ip, ip_header_length) != 0U)
        return;
    fragment = net_e1000_get_be16(ip + 6);
    if (fragment & 0x3FFFU)
        return;
    udp = ip + ip_header_length;
    udp_length = net_e1000_get_be16(udp + 4);
    if (net_e1000_get_be16(udp) != 67U ||
        net_e1000_get_be16(udp + 2) != 68U ||
        udp_length < 8U || udp_length > ip_length - ip_header_length)
        return;
    if (net_e1000_get_be16(udp + 6) != 0U &&
        !net_e1000_udp_checksum_valid(ip, udp, udp_length))
        return;
    net_e1000_process_dhcp(udp, udp_length);
}

int net_e1000_init(void)
{
    net_e1000_u32 i;
    if (net_e1000_initialized)
        return 1;
    net_e1000_registers = 0;
    net_e1000_lease = 0;
    net_e1000_ipv4[0] = net_e1000_ipv4[1] = 0;
    net_e1000_ipv4[2] = net_e1000_ipv4[3] = 0;
    if (!net_e1000_find_device())
        return 0;

    net_e1000_write_reg(NET_E1000_REG_IMC, NET_E1000_U32_MAX);
    net_e1000_write_reg(NET_E1000_REG_RCTL, 0);
    net_e1000_write_reg(NET_E1000_REG_TCTL, 0);
    net_e1000_write_reg(NET_E1000_REG_CTRL, 1U << 26);
    for (i = 0; i < NET_E1000_TIMEOUT; ++i) {
        if ((net_e1000_read_reg(NET_E1000_REG_CTRL) & (1U << 26)) == 0U)
            break;
    }
    if (i == NET_E1000_TIMEOUT || !net_e1000_read_mac())
        return 0;

    net_e1000_write_reg(NET_E1000_REG_CTRL,
                        net_e1000_read_reg(NET_E1000_REG_CTRL) |
                        NET_E1000_CTRL_SLU);

    if (!net_e1000_setup_rings())
        return 0;
    net_e1000_write_reg(NET_E1000_REG_RAL,
        (net_e1000_u32)net_e1000_mac[0] |
        ((net_e1000_u32)net_e1000_mac[1] << 8) |
        ((net_e1000_u32)net_e1000_mac[2] << 16) |
        ((net_e1000_u32)net_e1000_mac[3] << 24));
    net_e1000_write_reg(NET_E1000_REG_RAH,
        (net_e1000_u32)net_e1000_mac[4] |
        ((net_e1000_u32)net_e1000_mac[5] << 8) | (1U << 31));
    net_e1000_write_reg(NET_E1000_REG_TIPG, 0x0060200AU);
    net_e1000_write_reg(NET_E1000_REG_TCTL,
                        (1U << 1) | (1U << 3) | (0x10U << 4) | (0x40U << 12));
    net_e1000_write_reg(NET_E1000_REG_RCTL,
                        (1U << 1) | (1U << 15) | (1U << 26));
    net_e1000_initialized = 1;
    net_e1000_dhcp_state = NET_E1000_DHCP_DISCOVER;
    net_e1000_retry_ticks = 0;
    net_e1000_retry_interval = NET_E1000_DHCP_RETRY;
    net_e1000_send_dhcp(NET_E1000_DHCP_DISCOVER);
    return 1;
}

void net_e1000_poll(void)
{
    net_e1000_u32 handled = 0;
    if (!net_e1000_initialized)
        return;

    while (handled < NET_E1000_RING_COUNT) {
        volatile struct net_e1000_rx_desc *descriptor =
            &net_e1000_rx_ring[net_e1000_rx_index];
        net_e1000_u32 length;
        if ((descriptor->status & 1U) == 0U)
            break;

        __asm__ __volatile__("" : : : "memory");
        length = descriptor->length;
        if ((descriptor->status & 2U) != 0U &&
            descriptor->errors == 0U &&
            length >= 14U && length <= NET_E1000_BUFFER_SIZE)
            net_e1000_process_frame(net_e1000_rx_buffers[net_e1000_rx_index],
                                    length);

        descriptor->length = 0;
        descriptor->checksum = 0;
        descriptor->errors = 0;
        descriptor->status = 0;
        descriptor->special = 0;
        __asm__ __volatile__("" : : : "memory");
        net_e1000_write_reg(NET_E1000_REG_RDT, net_e1000_rx_index);
        net_e1000_rx_index = (net_e1000_rx_index + 1U) %
                             NET_E1000_RING_COUNT;
        ++handled;
    }

    if (!net_e1000_lease && net_e1000_dhcp_state != NET_E1000_DHCP_ACK) {
        ++net_e1000_retry_ticks;
        if (net_e1000_retry_ticks >= net_e1000_retry_interval) {
            net_e1000_retry_ticks = 0;
            if (net_e1000_dhcp_state == NET_E1000_DHCP_REQUEST)
                net_e1000_send_dhcp(NET_E1000_DHCP_REQUEST);
            else
                net_e1000_send_dhcp(NET_E1000_DHCP_DISCOVER);
            if (net_e1000_retry_interval < 8000000U)
                net_e1000_retry_interval *= 2U;
            if (net_e1000_retry_interval > 8000000U)
                net_e1000_retry_interval = 8000000U;
        }
    }
}

int net_e1000_has_lease(void)
{
    return net_e1000_lease;
}

void net_e1000_get_ipv4(unsigned char out[4])
{
    net_e1000_u32 i;
    if (!out)
        return;
    for (i = 0; i < 4U; ++i)
        out[i] = net_e1000_lease ? net_e1000_ipv4[i] : 0U;
}

int net_e1000_link_up(void)
{
    return net_e1000_initialized &&
           (net_e1000_read_reg(NET_E1000_REG_STATUS) & (1U << 1)) != 0U;
}
