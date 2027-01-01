#include "ahci.h"

typedef unsigned char ahci_u8;
typedef unsigned short ahci_u16;
typedef unsigned int ahci_u32;
typedef unsigned long long ahci_u64;

#define AHCI_PCI_ADDRESS       0x0CF8U
#define AHCI_PCI_DATA          0x0CFCU
#define AHCI_PCI_CLASS         0x01U
#define AHCI_PCI_SUBCLASS      0x06U
#define AHCI_PCI_PROGIF        0x01U
#define AHCI_MAX_DISKS         32U
#define AHCI_SECTOR_SIZE       512U
#define AHCI_MAX_SECTORS       8U
#define AHCI_DMA_BYTES         (AHCI_SECTOR_SIZE * AHCI_MAX_SECTORS)
#define AHCI_TIMEOUT           1000000U

#define AHCI_REG_GHC           0x04U
#define AHCI_REG_PI            0x0CU
#define AHCI_REG_CAP2          0x24U
#define AHCI_REG_BOHC          0x28U
#define AHCI_PORT_BASE         0x100U
#define AHCI_PORT_STRIDE       0x80U
#define AHCI_PORT_CLB          0x00U
#define AHCI_PORT_CLBU         0x04U
#define AHCI_PORT_FB           0x08U
#define AHCI_PORT_FBU          0x0CU
#define AHCI_PORT_IS           0x10U
#define AHCI_PORT_CMD          0x18U
#define AHCI_PORT_TFD          0x20U
#define AHCI_PORT_SIG          0x24U
#define AHCI_PORT_SSTS         0x28U
#define AHCI_PORT_SERR         0x30U
#define AHCI_PORT_SACT         0x34U
#define AHCI_PORT_CI           0x38U

#define AHCI_GHC_AE            (1U << 31)
#define AHCI_GHC_IE            (1U << 1)
#define AHCI_PCMD_ST           (1U << 0)
#define AHCI_PCMD_FRE          (1U << 4)
#define AHCI_PCMD_FR           (1U << 14)
#define AHCI_PCMD_CR           (1U << 15)
#define AHCI_PTFD_ERR          (1U << 0)
#define AHCI_PTFD_DF           (1U << 5)
#define AHCI_PTFD_DRQ          (1U << 3)
#define AHCI_PTFD_BSY          (1U << 7)
#define AHCI_PIS_TFES          (1U << 30)
#define AHCI_SIG_ATA           0x00000101U

#define AHCI_CMD_IDENTIFY      0xECU
#define AHCI_CMD_READ_DMA_EXT  0x25U
#define AHCI_CMD_WRITE_DMA_EXT 0x35U
#define AHCI_CMD_FLUSH_EXT     0xEAU

struct ahci_command_header {
    ahci_u16 flags;
    ahci_u16 prdt_length;
    volatile ahci_u32 transferred;
    ahci_u32 table_address;
    ahci_u32 table_address_upper;
    ahci_u32 reserved[4];
};

struct ahci_prdt_entry {
    ahci_u32 data_address;
    ahci_u32 data_address_upper;
    ahci_u32 reserved;
    ahci_u32 byte_count_and_interrupt;
};

struct ahci_command_table {
    ahci_u8 command_fis[64];
    ahci_u8 atapi_command[16];
    ahci_u8 reserved[48];
    struct ahci_prdt_entry prdt;
    ahci_u8 padding[112];
};

struct ahci_disk {
    volatile ahci_u8 *registers;
    ahci_u64 sectors;
    ahci_u32 bus;
    ahci_u32 device;
    ahci_u32 port;
};

static struct ahci_disk ahci_disks[AHCI_MAX_DISKS];
static struct ahci_command_header ahci_command_lists[AHCI_MAX_DISKS][32]
    __attribute__((aligned(1024)));
static ahci_u8 ahci_received_fis[AHCI_MAX_DISKS][256]
    __attribute__((aligned(256)));
static struct ahci_command_table ahci_command_tables[AHCI_MAX_DISKS]
    __attribute__((aligned(256)));
static ahci_u8 ahci_dma_buffer[AHCI_DMA_BYTES]
    __attribute__((aligned(4096)));
static ahci_u32 ahci_disks_found;
static int ahci_initialized;

static inline void ahci_outl(ahci_u16 port, ahci_u32 value)
{
    __asm__ __volatile__("outl %0, %w1" : : "a"(value), "Nd"(port));
}

static inline ahci_u16 ahci_inw(ahci_u16 port)
{
    ahci_u16 value;
    __asm__ __volatile__("inw %w1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void ahci_outw(ahci_u16 port, ahci_u16 value)
{
    __asm__ __volatile__("outw %0, %w1" : : "a"(value), "Nd"(port));
}

static inline ahci_u32 ahci_inl(ahci_u16 port)
{
    ahci_u32 value;
    __asm__ __volatile__("inl %w1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static ahci_u32 ahci_pci_read(ahci_u8 bus, ahci_u8 device,
                              ahci_u8 function, ahci_u8 offset)
{
    ahci_u32 address = 0x80000000U |
        ((ahci_u32)bus << 16) | ((ahci_u32)device << 11) |
        ((ahci_u32)function << 8) | ((ahci_u32)offset & 0xFCU);
    ahci_outl(AHCI_PCI_ADDRESS, address);
    return ahci_inl(AHCI_PCI_DATA);
}

static void ahci_pci_enable(ahci_u8 bus, ahci_u8 device,
                            ahci_u8 function)
{
    ahci_u32 address = 0x80000000U |
        ((ahci_u32)bus << 16) | ((ahci_u32)device << 11) |
        ((ahci_u32)function << 8) | 0x04U;
    ahci_u16 command;

    ahci_outl(AHCI_PCI_ADDRESS, address);
    command = ahci_inw(AHCI_PCI_DATA);
    command |= (1U << 1) | (1U << 2);
    ahci_outw(AHCI_PCI_DATA, command);
}

static ahci_u32 ahci_read_reg(volatile ahci_u8 *base, ahci_u32 offset)
{
    return *(volatile ahci_u32 *)(base + offset);
}

static void ahci_write_reg(volatile ahci_u8 *base, ahci_u32 offset,
                           ahci_u32 value)
{
    *(volatile ahci_u32 *)(base + offset) = value;
}

static ahci_u32 ahci_port_offset(ahci_u32 port, ahci_u32 offset)
{
    return AHCI_PORT_BASE + port * AHCI_PORT_STRIDE + offset;
}

static int ahci_dma_address(const void *pointer, ahci_u32 bytes,
                            ahci_u32 *address_out)
{
    ahci_u64 address = (ahci_u64)pointer;

    if (address == 0 || address >= 0x100000000ULL ||
        (ahci_u64)bytes > 0x100000000ULL - address) {
        return 0;
    }
    *address_out = (ahci_u32)address;
    return 1;
}

static int ahci_wait_clear(volatile ahci_u8 *registers, ahci_u32 offset,
                           ahci_u32 mask)
{
    ahci_u32 timeout;
    for (timeout = 0; timeout < AHCI_TIMEOUT; ++timeout) {
        if ((ahci_read_reg(registers, offset) & mask) == 0) {
            return 1;
        }
    }
    return 0;
}

static void ahci_zero(ahci_u8 *data, ahci_u32 length)
{
    ahci_u32 i;
    for (i = 0; i < length; ++i) {
        data[i] = 0;
    }
}

static int ahci_stop_port(volatile ahci_u8 *registers, ahci_u32 port)
{
    ahci_u32 command_offset = ahci_port_offset(port, AHCI_PORT_CMD);
    ahci_u32 command = ahci_read_reg(registers, command_offset);

    command &= ~AHCI_PCMD_ST;
    ahci_write_reg(registers, command_offset, command);
    if (!ahci_wait_clear(registers, command_offset, AHCI_PCMD_CR)) {
        return 0;
    }
    command = ahci_read_reg(registers, command_offset);
    command &= ~AHCI_PCMD_FRE;
    ahci_write_reg(registers, command_offset, command);
    return ahci_wait_clear(registers, command_offset, AHCI_PCMD_FR);
}

static int ahci_prepare_port(volatile ahci_u8 *registers, ahci_u32 port,
                             ahci_u32 disk_slot)
{
    ahci_u32 command_offset = ahci_port_offset(port, AHCI_PORT_CMD);
    ahci_u32 clb;
    ahci_u32 fb;
    ahci_u32 command;

    if (!ahci_dma_address(ahci_command_lists[disk_slot], 1024U, &clb) ||
        !ahci_dma_address(ahci_received_fis[disk_slot], 256U, &fb)) {
        return 0;
    }
    if (!ahci_stop_port(registers, port)) {
        return 0;
    }

    ahci_write_reg(registers, ahci_port_offset(port, AHCI_PORT_CLB), clb);
    ahci_write_reg(registers, ahci_port_offset(port, AHCI_PORT_CLBU), 0);
    ahci_write_reg(registers, ahci_port_offset(port, AHCI_PORT_FB), fb);
    ahci_write_reg(registers, ahci_port_offset(port, AHCI_PORT_FBU), 0);
    ahci_zero((ahci_u8 *)ahci_command_lists[disk_slot], 1024U);
    ahci_zero(ahci_received_fis[disk_slot], 256U);
    ahci_write_reg(registers, ahci_port_offset(port, AHCI_PORT_IS), 0xFFFFFFFFU);
    ahci_write_reg(registers, ahci_port_offset(port, AHCI_PORT_SERR), 0xFFFFFFFFU);

    command = ahci_read_reg(registers, command_offset);
    command |= AHCI_PCMD_FRE;
    ahci_write_reg(registers, command_offset, command);
    command |= AHCI_PCMD_ST;
    ahci_write_reg(registers, command_offset, command);
    return 1;
}

static int ahci_issue(ahci_u32 disk_slot, ahci_u8 command,
                      ahci_u64 lba, ahci_u32 count, int write,
                      ahci_u32 byte_count)
{
    struct ahci_disk *disk = &ahci_disks[disk_slot];
    struct ahci_command_header *header = &ahci_command_lists[disk_slot][0];
    struct ahci_command_table *table = &ahci_command_tables[disk_slot];
    volatile ahci_u8 *registers = disk->registers;
    ahci_u32 port = disk->port;
    ahci_u32 status_offset = ahci_port_offset(port, AHCI_PORT_TFD);
    ahci_u32 issue_offset = ahci_port_offset(port, AHCI_PORT_CI);
    ahci_u32 is_offset = ahci_port_offset(port, AHCI_PORT_IS);
    ahci_u32 table_address;
    ahci_u32 dma_address = 0;
    ahci_u32 timeout;

    if (!ahci_dma_address(table, sizeof(*table), &table_address)) {
        return -1;
    }
    if (byte_count != 0 &&
        !ahci_dma_address(ahci_dma_buffer, byte_count, &dma_address)) {
        return -1;
    }

    for (timeout = 0; timeout < AHCI_TIMEOUT; ++timeout) {
        ahci_u32 task_file = ahci_read_reg(registers, status_offset);
        if (task_file & (AHCI_PTFD_ERR | AHCI_PTFD_DF)) {
            return -1;
        }
        if ((task_file & (AHCI_PTFD_BSY | AHCI_PTFD_DRQ)) == 0) {
            break;
        }
    }
    if (timeout == AHCI_TIMEOUT ||
        (ahci_read_reg(registers, issue_offset) & 1U) != 0 ||
        (ahci_read_reg(registers,
                       ahci_port_offset(port, AHCI_PORT_SACT)) & 1U) != 0) {
        return -1;
    }

    ahci_zero((ahci_u8 *)header, sizeof(*header));
    ahci_zero((ahci_u8 *)table, sizeof(*table));
    header->flags = (ahci_u16)(5U | (write ? (1U << 6) : 0U));
    header->prdt_length = byte_count == 0 ? 0U : 1U;
    header->table_address = table_address;
    if (byte_count != 0) {
        table->prdt.data_address = dma_address;
        table->prdt.byte_count_and_interrupt = byte_count - 1U;
    }

    table->command_fis[0] = 0x27U;
    table->command_fis[1] = 0x80U;
    table->command_fis[2] = command;
    if (command == AHCI_CMD_READ_DMA_EXT ||
        command == AHCI_CMD_WRITE_DMA_EXT) {
        table->command_fis[4] = (ahci_u8)lba;
        table->command_fis[5] = (ahci_u8)(lba >> 8);
        table->command_fis[6] = (ahci_u8)(lba >> 16);
        table->command_fis[7] = 0x40U;
        table->command_fis[8] = (ahci_u8)(lba >> 24);
        table->command_fis[9] = (ahci_u8)(lba >> 32);
        table->command_fis[10] = (ahci_u8)(lba >> 40);
        table->command_fis[12] = (ahci_u8)count;
        table->command_fis[13] = (ahci_u8)(count >> 8);
    }

    ahci_write_reg(registers, is_offset, 0xFFFFFFFFU);
    __asm__ __volatile__("" : : : "memory");
    ahci_write_reg(registers, issue_offset, 1U);

    for (timeout = 0; timeout < AHCI_TIMEOUT; ++timeout) {
        if ((ahci_read_reg(registers, issue_offset) & 1U) == 0) {
            break;
        }
        if (ahci_read_reg(registers, is_offset) & AHCI_PIS_TFES) {
            return -1;
        }
    }
    if (timeout == AHCI_TIMEOUT ||
        (ahci_read_reg(registers, is_offset) & AHCI_PIS_TFES) != 0 ||
        (ahci_read_reg(registers, status_offset) &
         (AHCI_PTFD_ERR | AHCI_PTFD_DF)) != 0) {
        return -1;
    }
    __asm__ __volatile__("" : : : "memory");
    return 0;
}

static int ahci_identify(ahci_u32 disk_slot, ahci_u64 *sectors_out)
{
    ahci_u16 *identify = (ahci_u16 *)ahci_dma_buffer;
    ahci_u64 sectors;

    if (ahci_issue(disk_slot, AHCI_CMD_IDENTIFY, 0, 0, 0,
                   AHCI_SECTOR_SIZE) != 0) {
        return 0;
    }
    if ((identify[83] & (1U << 10)) == 0) {
        return 0;
    }
    sectors = ((ahci_u64)identify[103] << 48) |
              ((ahci_u64)identify[102] << 32) |
              ((ahci_u64)identify[101] << 16) |
               (ahci_u64)identify[100];
    if (sectors == 0 || sectors > 0x0001000000000000ULL) {
        return 0;
    }
    *sectors_out = sectors;
    return 1;
}

static int ahci_handoff(volatile ahci_u8 *registers)
{
    ahci_u32 timeout;
    ahci_u32 value;

    if ((ahci_read_reg(registers, AHCI_REG_CAP2) & 1U) == 0) {
        return 1;
    }
    value = ahci_read_reg(registers, AHCI_REG_BOHC);
    ahci_write_reg(registers, AHCI_REG_BOHC, value | (1U << 1));
    for (timeout = 0; timeout < AHCI_TIMEOUT; ++timeout) {
        value = ahci_read_reg(registers, AHCI_REG_BOHC);
        if ((value & ((1U << 0) | (1U << 4))) == 0) {
            return 1;
        }
    }
    return 0;
}

static void ahci_scan_controller(ahci_u8 bus, ahci_u8 device,
                                 ahci_u8 function)
{
    ahci_u32 bar;
    ahci_u64 base;
    ahci_u32 implemented;
    ahci_u32 port;
    volatile ahci_u8 *registers;

    bar = ahci_pci_read(bus, device, function, 0x24U);
    if ((bar & 1U) != 0 || ((bar >> 1) & 3U) == 1U ||
        ((bar >> 1) & 3U) == 3U) {
        return;
    }
    base = (ahci_u64)(bar & 0xFFFFFFF0U);
    if (((bar >> 1) & 3U) == 2U) {
        base |= (ahci_u64)ahci_pci_read(bus, device, function, 0x28U) << 32;
    }
    if (base == 0 || base >= 0x100000000ULL) {
        return;
    }
    ahci_pci_enable(bus, device, function);
    registers = (volatile ahci_u8 *)base;
    if (!ahci_handoff(registers)) {
        return;
    }
    ahci_write_reg(registers, AHCI_REG_GHC,
                   (ahci_read_reg(registers, AHCI_REG_GHC) |
                    AHCI_GHC_AE) & ~AHCI_GHC_IE);
    implemented = ahci_read_reg(registers, AHCI_REG_PI);

    for (port = 0; port < 32U && ahci_disks_found < AHCI_MAX_DISKS; ++port) {
        ahci_u32 ssts;
        ahci_u32 slot;
        ahci_u64 sectors;

        if ((implemented & (1U << port)) == 0) {
            continue;
        }
        ssts = ahci_read_reg(registers,
                             ahci_port_offset(port, AHCI_PORT_SSTS));
        if ((ssts & 0x0FU) != 3U || ((ssts >> 8) & 0x0FU) != 1U ||
            ahci_read_reg(registers,
                          ahci_port_offset(port, AHCI_PORT_SIG)) !=
                AHCI_SIG_ATA) {
            continue;
        }
        slot = ahci_disks_found;
        if (!ahci_prepare_port(registers, port, slot)) {
            continue;
        }
        ahci_disks[slot].registers = registers;
        ahci_disks[slot].port = port;
        if (!ahci_identify(slot, &sectors)) {
            continue;
        }
        ahci_disks[slot].sectors = sectors;
        ahci_disks[slot].bus = bus;
        ahci_disks[slot].device = device;
        ++ahci_disks_found;
    }
}

int ahci_init(void)
{
    ahci_u32 bus;
    ahci_u32 device;
    ahci_u32 function;
    ahci_u32 dma_address;

    if (ahci_initialized) {
        return (int)ahci_disks_found;
    }
    ahci_initialized = 1;
    ahci_disks_found = 0;
    if (!ahci_dma_address(ahci_dma_buffer, sizeof(ahci_dma_buffer),
                          &dma_address)) {
        return 0;
    }

    for (bus = 0; bus < 256U; ++bus) {
        for (device = 0; device < 32U; ++device) {
            ahci_u32 first = ahci_pci_read((ahci_u8)bus, (ahci_u8)device,
                                           0, 0);
            ahci_u32 header;

            if ((first & 0xFFFFU) == 0xFFFFU) {
                continue;
            }
            header = ahci_pci_read((ahci_u8)bus, (ahci_u8)device, 0, 0x0CU);
            for (function = 0; function < 8U; ++function) {
                ahci_u32 id;
                ahci_u32 class_code;

                if (function != 0 && (header & (1U << 23)) == 0) {
                    break;
                }
                id = function == 0 ? first :
                    ahci_pci_read((ahci_u8)bus, (ahci_u8)device,
                                  (ahci_u8)function, 0);
                if ((id & 0xFFFFU) == 0xFFFFU) {
                    continue;
                }
                class_code = ahci_pci_read((ahci_u8)bus, (ahci_u8)device,
                                           (ahci_u8)function, 0x08U);
                if (((class_code >> 24) & 0xFFU) == AHCI_PCI_CLASS &&
                    ((class_code >> 16) & 0xFFU) == AHCI_PCI_SUBCLASS &&
                    ((class_code >> 8) & 0xFFU) == AHCI_PCI_PROGIF) {
                    ahci_scan_controller((ahci_u8)bus, (ahci_u8)device,
                                         (ahci_u8)function);
                }
            }
        }
    }
    return (int)ahci_disks_found;
}

int ahci_disk_count(void)
{
    return (int)ahci_disks_found;
}

int ahci_disk_info(int index, unsigned long long *sectors_out,
                   unsigned int *pci_bus, unsigned int *pci_device,
                   unsigned int *port)
{
    struct ahci_disk *disk;

    if (index < 0 || (ahci_u32)index >= ahci_disks_found) {
        return 0;
    }
    disk = &ahci_disks[index];
    if (sectors_out != 0) {
        *sectors_out = disk->sectors;
    }
    if (pci_bus != 0) {
        *pci_bus = disk->bus;
    }
    if (pci_device != 0) {
        *pci_device = disk->device;
    }
    if (port != 0) {
        *port = disk->port;
    }
    return 1;
}

static int ahci_transfer(int index, ahci_u64 lba, ahci_u32 count,
                         ahci_u8 *buffer, int write)
{
    struct ahci_disk *disk;
    ahci_u64 buffer_address;
    ahci_u32 remaining;
    ahci_u32 completed;

    if (index < 0 || (ahci_u32)index >= ahci_disks_found ||
        buffer == 0 || count == 0) {
        return -1;
    }
    disk = &ahci_disks[index];
    if (lba >= disk->sectors ||
        (ahci_u64)count > disk->sectors - lba) {
        return -1;
    }
    buffer_address = (ahci_u64)buffer;
    if (buffer_address == 0 ||
        (ahci_u64)count * AHCI_SECTOR_SIZE >
            0xFFFFFFFFFFFFFFFFULL - buffer_address) {
        return -1;
    }

    remaining = count;
    completed = 0;
    while (remaining != 0) {
        ahci_u32 chunk = remaining > AHCI_MAX_SECTORS
            ? AHCI_MAX_SECTORS : remaining;
        ahci_u32 bytes = chunk * AHCI_SECTOR_SIZE;
        ahci_u32 i;
        ahci_u8 *caller = buffer +
            (ahci_u64)completed * AHCI_SECTOR_SIZE;

        if (write) {
            for (i = 0; i < bytes; ++i) {
                ahci_dma_buffer[i] = caller[i];
            }
        }
        if (ahci_issue((ahci_u32)index,
                       write ? AHCI_CMD_WRITE_DMA_EXT
                             : AHCI_CMD_READ_DMA_EXT,
                       lba + completed, chunk, write, bytes) != 0) {
            return -1;
        }
        if (!write) {
            for (i = 0; i < bytes; ++i) {
                caller[i] = ahci_dma_buffer[i];
            }
        }
        remaining -= chunk;
        completed += chunk;
    }
    return 0;
}

int ahci_read_sectors(int index, unsigned long long lba, unsigned int count,
                      unsigned char *buffer)
{
    return ahci_transfer(index, lba, count, buffer, 0);
}

int ahci_write_sectors(int index, unsigned long long lba, unsigned int count,
                       const unsigned char *buffer)
{
    return ahci_transfer(index, lba, count, (ahci_u8 *)buffer, 1);
}

int ahci_flush(int index)
{
    if (index < 0 || (ahci_u32)index >= ahci_disks_found) {
        return -1;
    }
    return ahci_issue((ahci_u32)index, AHCI_CMD_FLUSH_EXT, 0, 0, 0, 0);
}
