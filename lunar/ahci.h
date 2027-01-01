#ifndef LUNAR_AHCI_H
#define LUNAR_AHCI_H

/* Discover AHCI controllers and ATA SATA disks. Returns the disk count. */
int ahci_init(void);

/* Number of disks found by ahci_init(). */
int ahci_disk_count(void);

/* Returns 1 on success, 0 for an invalid index. Output pointers are optional. */
int ahci_disk_info(int index, unsigned long long *sectors_out,
                   unsigned int *pci_bus, unsigned int *pci_device,
                   unsigned int *port);

/* Sector transfers and cache flush return 0 on success and nonzero on error. */
int ahci_read_sectors(int index, unsigned long long lba, unsigned int count,
                      unsigned char *buffer);
int ahci_write_sectors(int index, unsigned long long lba, unsigned int count,
                       const unsigned char *buffer);
int ahci_flush(int index);

#endif
