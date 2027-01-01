#include "storage.h"
#include "ata.h"
#include "ahci.h"

#define STORAGE_MAX_DISKS 18
#define STORAGE_ATA 1
#define STORAGE_AHCI 2
#define STORAGE_BATCH_SECTORS 128

typedef struct {
    unsigned int type;
    unsigned int device;
    unsigned long long sectors;
    unsigned int pci_bus;
    unsigned int pci_device;
    unsigned int port;
} storage_disk;

static storage_disk g_storage_disks[STORAGE_MAX_DISKS];
static int g_storage_disk_count;
static int g_storage_initialized;

static void storage_add_disk(unsigned int type, unsigned int device,
                             unsigned long long sectors,
                             unsigned int bus, unsigned int pci_device,
                             unsigned int port)
{
    storage_disk *disk;

    if (g_storage_disk_count >= STORAGE_MAX_DISKS || sectors == 0) {
        return;
    }
    disk = &g_storage_disks[g_storage_disk_count++];
    disk->type = type;
    disk->device = device;
    disk->sectors = sectors;
    disk->pci_bus = bus;
    disk->pci_device = pci_device;
    disk->port = port;
}

int storage_init(void)
{
    unsigned long long sectors;
    unsigned int index;

    if (g_storage_initialized) {
        return g_storage_disk_count;
    }
    g_storage_initialized = 1;
    g_storage_disk_count = 0;

    for (index = 0; index < 2; ++index) {
        sectors = 0;
        if (ata_detect((int)index, &sectors)) {
            storage_add_disk(STORAGE_ATA, index, sectors, 0, 0, 0);
        }
    }

    ahci_init();
    for (index = 0; index < (unsigned int)ahci_disk_count(); ++index) {
        unsigned int bus;
        unsigned int pci_device;
        unsigned int port;

        sectors = 0;
        if (ahci_disk_info((int)index, &sectors,
                           &bus, &pci_device, &port)) {
            storage_add_disk(STORAGE_AHCI, index, sectors,
                             bus, pci_device, port);
        }
    }
    return g_storage_disk_count;
}

int storage_disk_count(void)
{
    return g_storage_disk_count;
}

static void storage_name_copy(char *destination, int capacity,
                              const char *source)
{
    int i;

    if (capacity <= 0) {
        return;
    }
    for (i = 0; i + 1 < capacity && source[i] != 0; ++i) {
        destination[i] = source[i];
    }
    destination[i] = 0;
}

static void storage_name_number(char *destination, int capacity,
                                const char *prefix, unsigned int value)
{
    char digits[10];
    int count = 0;
    int position = 0;

    while (prefix[position] != 0 && position + 1 < capacity) {
        destination[position] = prefix[position];
        ++position;
    }
    while (value > 0 && count < (int)sizeof(digits)) {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    }
    if (count == 0) {
        digits[count++] = '0';
    }
    while (count > 0 && position + 1 < capacity) {
        destination[position++] = digits[--count];
    }
    destination[position] = 0;
}

int storage_disk_info(int index, char *name, int name_capacity,
                      unsigned long long *sectors_out)
{
    const storage_disk *disk;

    if (index < 0 || index >= g_storage_disk_count) {
        return -1;
    }
    disk = &g_storage_disks[index];
    if (sectors_out != 0) {
        *sectors_out = disk->sectors;
    }
    if (name != 0 && name_capacity > 0) {
        if (disk->type == STORAGE_ATA) {
            storage_name_copy(name, name_capacity,
                              disk->device == 0
                              ? "IDE Primary Master"
                              : "IDE Primary Slave");
        } else {
            int length;

            storage_name_number(name, name_capacity, "AHCI bus ",
                                disk->pci_bus);
            length = 0;
            while (length + 1 < name_capacity && name[length] != 0) {
                ++length;
            }
            storage_name_number(name + length, name_capacity - length,
                                " device ", disk->pci_device);
            length = 0;
            while (length + 1 < name_capacity && name[length] != 0) {
                ++length;
            }
            storage_name_number(name + length, name_capacity - length,
                                " port ", disk->port);
        }
    }
    return 0;
}

int storage_read_sectors(int index, unsigned long long lba,
                         unsigned int count, unsigned char *buffer)
{
    const storage_disk *disk;
    unsigned int completed = 0;

    if (index < 0 || index >= g_storage_disk_count || buffer == 0 ||
        lba > g_storage_disks[index].sectors ||
        (unsigned long long)count >
            g_storage_disks[index].sectors - lba) {
        return -1;
    }
    disk = &g_storage_disks[index];
    while (completed < count) {
        unsigned int batch = count - completed;
        int result;

        if (batch > STORAGE_BATCH_SECTORS) {
            batch = STORAGE_BATCH_SECTORS;
        }
        if (disk->type == STORAGE_ATA) {
            result = ata_read_sectors((int)disk->device, lba + completed,
                                      batch, buffer + completed * 512u);
        } else {
            result = ahci_read_sectors((int)disk->device, lba + completed,
                                       batch, buffer + completed * 512u);
        }
        if (result != 0) {
            return result;
        }
        completed += batch;
    }
    return 0;
}

int storage_write_sectors(int index, unsigned long long lba,
                          unsigned int count, const unsigned char *buffer)
{
    const storage_disk *disk;
    unsigned int completed = 0;

    if (index < 0 || index >= g_storage_disk_count || buffer == 0 ||
        lba > g_storage_disks[index].sectors ||
        (unsigned long long)count >
            g_storage_disks[index].sectors - lba) {
        return -1;
    }
    disk = &g_storage_disks[index];
    while (completed < count) {
        unsigned int batch = count - completed;
        int result;

        if (batch > STORAGE_BATCH_SECTORS) {
            batch = STORAGE_BATCH_SECTORS;
        }
        if (disk->type == STORAGE_ATA) {
            result = ata_write_sectors((int)disk->device, lba + completed,
                                       batch, buffer + completed * 512u);
        } else {
            result = ahci_write_sectors((int)disk->device, lba + completed,
                                        batch, buffer + completed * 512u);
        }
        if (result != 0) {
            return result;
        }
        completed += batch;
    }
    return 0;
}

int storage_flush(int index)
{
    const storage_disk *disk;

    if (index < 0 || index >= g_storage_disk_count) {
        return -1;
    }
    disk = &g_storage_disks[index];
    if (disk->type == STORAGE_ATA) {
        return ata_flush((int)disk->device);
    }
    return ahci_flush((int)disk->device);
}
