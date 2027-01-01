#ifndef LUNAR_STORAGE_H
#define LUNAR_STORAGE_H

int storage_init(void);
int storage_disk_count(void);
int storage_disk_info(int index, char *name, int name_capacity,
                      unsigned long long *sectors_out);
int storage_read_sectors(int index, unsigned long long lba,
                         unsigned int count, unsigned char *buffer);
int storage_write_sectors(int index, unsigned long long lba,
                          unsigned int count, const unsigned char *buffer);
int storage_flush(int index);

#endif
