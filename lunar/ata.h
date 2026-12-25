/* =============================================================================
 * Lunar 系统 —— ATA PIO 磁盘驱动接口
 * -----------------------------------------------------------------------------
 * 目的：为安装程序提供「把系统镜像原样写入目标硬盘」的底层能力。
 *
 * 设计取舍：
 *   1. 只用传统 IDE 主通道（0x1F0）的 PIO 模式，不依赖 DMA / AHCI / 中断。
 *      与内核整体「无中断、纯轮询」的架构保持一致。
 *   2. 使用 LBA28 寻址，单盘上限 128GB，足够容纳本系统的镜像。
 *   3. 不实现分区表解析与文件系统：安装就是按扇区整盘覆盖写入，
 *      写入的镜像自带 isohybrid MBR，写完即可独立引导。
 *
 * 本头文件刻意不定义 uint8_t / uint16_t 等类型别名，
 * 避免与 kernel.c 中已有的同名 typedef 在同一编译单元内冲突。
 * ============================================================================= */

#ifndef LUNAR_ATA_H
#define LUNAR_ATA_H

/* 探测指定驱动器是否存在，并把总扇区数写入 sectors_out。
 *   drive：0 = 主盘（Primary Master），1 = 从盘（Primary Slave）
 *   返回：1 = 存在，0 = 不存在或探测失败 */
int ata_detect(int drive, unsigned long long *sectors_out);

/* 从指定 LBA 起连续写入 count 个扇区，buffer 按字节紧密排列。
 *   返回：0 = 成功，负数 = 失败原因（-1 设备忙超时，-2 数据请求超时，
 *         -3 写盘错误） */
int ata_write_sectors(int drive, unsigned long long lba,
                      unsigned int count, const unsigned char *buffer);

/* 从指定 LBA 起连续读取 count 个扇区到 buffer。
 *   返回：0 = 成功，负数 = 失败原因 */
int ata_read_sectors(int drive, unsigned long long lba,
                     unsigned int count, unsigned char *buffer);

/* 刷新驱动器写缓存，确保数据真正落盘。
 *   返回：0 = 成功，负数 = 失败 */
int ata_flush(int drive);

#endif /* LUNAR_ATA_H */