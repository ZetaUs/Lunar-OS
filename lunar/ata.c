/* =============================================================================
 * Lunar 系统 —— ATA PIO 磁盘驱动实现
 * -----------------------------------------------------------------------------
 * 只使用传统 IDE 主通道（0x1F0 / 0x3F6）的 PIO 模式，LBA28 寻址。
 * 全程轮询状态寄存器，不安装中断，与内核整体架构保持一致。
 *
 * 端口与寄存器（相对 0x1F0）：
 *   0 = 数据       1 = 错误/特性   2 = 扇区计数   3 = LBA 低
 *   4 = LBA 中     5 = LBA 高      6 = 驱动器/磁头 7 = 状态/命令
 *
 * 状态寄存器位：
 *   0x80 BSY 忙    0x40 DRDY 就绪   0x20 DF 设备故障
 *   0x08 DRQ 请求  0x01 ERR 错误
 *
 * 写盘流程（每个扇区）：
 *   等待 BSY 清除且 DRQ 置位 -> 通过数据端口写入 256 个 16 位字
 *   -> 读状态确认无 ERR/DF。整批写完后发送 FLUSH 命令把缓存刷入盘片。
 * ============================================================================= */

#include "ata.h"

#define ATA_IO_BASE    0x1F0    /* 主通道命令/数据端口基址 */
#define ATA_CTRL_BASE  0x3F6    /* 主通道控制/备用状态端口 */

#define ATA_REG_DATA      0
#define ATA_REG_ERROR     1
#define ATA_REG_SECCOUNT  2
#define ATA_REG_LBA0      3
#define ATA_REG_LBA1      4
#define ATA_REG_LBA2      5
#define ATA_REG_DRIVE     6
#define ATA_REG_STATUS    7
#define ATA_REG_COMMAND   7

#define ATA_SR_BSY   0x80
#define ATA_SR_DRDY  0x40
#define ATA_SR_DF    0x20
#define ATA_SR_DRQ   0x08
#define ATA_SR_ERR   0x01

#define ATA_CMD_READ_PIO   0x20
#define ATA_CMD_WRITE_PIO  0x30
#define ATA_CMD_IDENTIFY   0xEC
#define ATA_CMD_FLUSH      0xE7

#define ATA_LBA28_MAX      0x0FFFFFFFULL   /* LBA28 可寻址的最大扇区号 */
#define ATA_POLL_TIMEOUT   4000000        /* 轮询超时次数（端口读约百纳秒级） */

/* -----------------------------------------------------------------------------
 * 端口 I/O（本编译单元独立使用，不复用 kernel.c 中的同名内联函数）
 * -------------------------------------------------------------------------- */
static inline void ata_outb(unsigned short port, unsigned char value)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline unsigned char ata_inb(unsigned short port)
{
    unsigned char value;

    __asm__ __volatile__("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline unsigned short ata_inw(unsigned short port)
{
    unsigned short value;

    __asm__ __volatile__("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

/* 连续读入 words 个 16 位字：rep insw 使用 DX=端口、SI=缓冲、CX=字数 */
static inline void ata_insw(unsigned short port, void *buffer,
                            unsigned int words)
{
    __asm__ __volatile__("cld; rep insw"
                         : "+D"(buffer), "+c"(words)
                         : "d"(port)
                         : "memory");
}

/* 连续写出 words 个 16 位字：rep outsw 使用 DX=端口、SI=缓冲、CX=字数 */
static inline void ata_outsw(unsigned short port, const void *buffer,
                             unsigned int words)
{
    __asm__ __volatile__("cld; rep outsw"
                         : "+S"(buffer), "+c"(words)
                         : "d"(port)
                         : "memory");
}

/* 读 4 次备用状态端口即可满足 ATA 规范要求的 400ns 设备响应延时 */
static void ata_delay_400ns(void)
{
    int i;

    for (i = 0; i < 4; i++) {
        (void)ata_inb(ATA_CTRL_BASE);
    }
}

/* 等待 BSY 清除；总线浮空（0xFF）视为无设备 */
static int ata_wait_not_busy(unsigned int timeout)
{
    while (timeout-- > 0) {
        unsigned char status = ata_inb(ATA_IO_BASE + ATA_REG_STATUS);

        if (status == 0xFF) {
            return -1;
        }
        if ((status & ATA_SR_BSY) == 0) {
            return 0;
        }
    }
    return -1;
}

/* 等待 BSY 清除且 DRQ 置位；中途出现 ERR/DF 立即失败 */
static int ata_wait_drq(unsigned int timeout)
{
    while (timeout-- > 0) {
        unsigned char status = ata_inb(ATA_IO_BASE + ATA_REG_STATUS);

        if (status == 0xFF) {
            return -1;
        }
        if (status & (ATA_SR_ERR | ATA_SR_DF)) {
            return -1;
        }
        if ((status & ATA_SR_BSY) == 0 && (status & ATA_SR_DRQ)) {
            return 0;
        }
    }
    return -1;
}

/* 选中驱动器：bit4 区分主/从，bit6 置 1 使用 LBA 寻址 */
static void ata_select(int drive, unsigned int lba_high)
{
    unsigned char value = (unsigned char)(0xE0 | ((drive & 1) << 4)
                                          | (lba_high & 0x0F));

    ata_outb(ATA_IO_BASE + ATA_REG_DRIVE, value);
    ata_delay_400ns();
}

/* -----------------------------------------------------------------------------
 * 探测驱动器
 *   用 IDENTIFY DEVICE 命令读 256 字设备参数。
 *   ATAPI 设备（光驱）会返回非零的 LBA1/LBA2 签名，这里直接判为「非硬盘」。
 * -------------------------------------------------------------------------- */
int ata_detect(int drive, unsigned long long *sectors_out)
{
    unsigned short identify[256];
    unsigned long long sectors;
    unsigned char status;

    ata_select(drive, 0);
    if (ata_wait_not_busy(ATA_POLL_TIMEOUT) != 0) {
        return 0;
    }
    ata_outb(ATA_IO_BASE + ATA_REG_SECCOUNT, 0);
    ata_outb(ATA_IO_BASE + ATA_REG_LBA0, 0);
    ata_outb(ATA_IO_BASE + ATA_REG_LBA1, 0);
    ata_outb(ATA_IO_BASE + ATA_REG_LBA2, 0);
    ata_outb(ATA_IO_BASE + ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
    ata_delay_400ns();

    status = ata_inb(ATA_IO_BASE + ATA_REG_STATUS);
    if (status == 0 || status == 0xFF) {
        return 0;                       /* 该位置没有设备 */
    }
    if (ata_wait_not_busy(ATA_POLL_TIMEOUT) != 0) {
        return 0;
    }

    /* ATAPI 设备会在 LBA1/LBA2 留下 0x14/0xEB 签名，这里只接受纯 ATA 硬盘 */
    if (ata_inb(ATA_IO_BASE + ATA_REG_LBA1) != 0 ||
        ata_inb(ATA_IO_BASE + ATA_REG_LBA2) != 0) {
        return 0;
    }
    if (ata_wait_drq(ATA_POLL_TIMEOUT) != 0) {
        return 0;
    }

    ata_insw(ATA_IO_BASE + ATA_REG_DATA, identify, 256);

    if (identify[0] == 0) {
        return 0;                       /* 参数无效 */
    }

    /* word 60/61 是 LBA28 容量；为 0 时回退到 word 100~103 的 LBA48 容量 */
    sectors = ((unsigned long long)identify[61] << 16) | identify[60];
    if (sectors == 0) {
        sectors = ((unsigned long long)identify[103] << 48)
                | ((unsigned long long)identify[102] << 32)
                | ((unsigned long long)identify[101] << 16)
                |  (unsigned long long)identify[100];
    }
    if (sectors > ATA_LBA28_MAX + 1ULL) {
        sectors = ATA_LBA28_MAX + 1ULL; /* 驱动只支持 LBA28，按上限截断 */
    }

    if (sectors_out != 0) {
        *sectors_out = sectors;
    }
    return 1;
}

/* -----------------------------------------------------------------------------
 * 写入扇区
 *   一次调用最多写 256 个扇区（扇区计数寄存器 8 位，0 表示 256）。
 *   调用者按较小批量循环调用，既方便显示进度，也避免超时累积。
 * -------------------------------------------------------------------------- */
int ata_write_sectors(int drive, unsigned long long lba,
                      unsigned int count, const unsigned char *buffer)
{
    unsigned int i;
    unsigned int chunk = count;

    if (count == 0) {
        return 0;
    }
    if (lba > ATA_LBA28_MAX || lba + count > ATA_LBA28_MAX + 1ULL) {
        return -1;                      /* 超出 LBA28 可寻址范围 */
    }
    if (chunk > 256) {
        chunk = 256;
    }
    if (count > 256) {
        return -1;                      /* 由调用者分批，单次不超过 256 */
    }

    ata_select(drive, (unsigned int)(lba >> 24));
    if (ata_wait_not_busy(ATA_POLL_TIMEOUT) != 0) {
        return -1;
    }
    ata_outb(ATA_IO_BASE + ATA_REG_SECCOUNT, (unsigned char)(chunk & 0xFF));
    ata_outb(ATA_IO_BASE + ATA_REG_LBA0, (unsigned char)(lba & 0xFF));
    ata_outb(ATA_IO_BASE + ATA_REG_LBA1, (unsigned char)((lba >> 8) & 0xFF));
    ata_outb(ATA_IO_BASE + ATA_REG_LBA2, (unsigned char)((lba >> 16) & 0xFF));
    ata_outb(ATA_IO_BASE + ATA_REG_COMMAND, ATA_CMD_WRITE_PIO);
    ata_delay_400ns();

    for (i = 0; i < chunk; i++) {
        if (ata_wait_drq(ATA_POLL_TIMEOUT) != 0) {
            return -2;                  /* 设备未进入数据请求状态 */
        }
        ata_outsw(ATA_IO_BASE + ATA_REG_DATA, buffer, 256);
        buffer += 512;
        ata_delay_400ns();
    }

    if (ata_wait_not_busy(ATA_POLL_TIMEOUT) != 0) {
        return -2;
    }
    if (ata_inb(ATA_IO_BASE + ATA_REG_STATUS) & (ATA_SR_ERR | ATA_SR_DF)) {
        return -3;                      /* 写盘过程中设备报错 */
    }
    return 0;
}

/* -----------------------------------------------------------------------------
 * 读取扇区（安装程序用于写入后回读校验）
 * -------------------------------------------------------------------------- */
int ata_read_sectors(int drive, unsigned long long lba,
                     unsigned int count, unsigned char *buffer)
{
    unsigned int i;

    if (count == 0) {
        return 0;
    }
    if (count > 256) {
        return -1;
    }
    if (lba > ATA_LBA28_MAX || lba + count > ATA_LBA28_MAX + 1ULL) {
        return -1;
    }

    ata_select(drive, (unsigned int)(lba >> 24));
    if (ata_wait_not_busy(ATA_POLL_TIMEOUT) != 0) {
        return -1;
    }
    ata_outb(ATA_IO_BASE + ATA_REG_SECCOUNT, (unsigned char)(count & 0xFF));
    ata_outb(ATA_IO_BASE + ATA_REG_LBA0, (unsigned char)(lba & 0xFF));
    ata_outb(ATA_IO_BASE + ATA_REG_LBA1, (unsigned char)((lba >> 8) & 0xFF));
    ata_outb(ATA_IO_BASE + ATA_REG_LBA2, (unsigned char)((lba >> 16) & 0xFF));
    ata_outb(ATA_IO_BASE + ATA_REG_COMMAND, ATA_CMD_READ_PIO);
    ata_delay_400ns();

    for (i = 0; i < count; i++) {
        if (ata_wait_drq(ATA_POLL_TIMEOUT) != 0) {
            return -2;
        }
        ata_insw(ATA_IO_BASE + ATA_REG_DATA, buffer, 256);
        buffer += 512;
        ata_delay_400ns();
    }

    if (ata_wait_not_busy(ATA_POLL_TIMEOUT) != 0) {
        return -2;
    }
    if (ata_inb(ATA_IO_BASE + ATA_REG_STATUS) & (ATA_SR_ERR | ATA_SR_DF)) {
        return -3;
    }
    return 0;
}

/* -----------------------------------------------------------------------------
 * 刷新写缓存：FLUSH CACHE 命令，等待 BSY 清除即表示数据已落盘
 * -------------------------------------------------------------------------- */
int ata_flush(int drive)
{
    ata_select(drive, 0);
    if (ata_wait_not_busy(ATA_POLL_TIMEOUT) != 0) {
        return -1;
    }
    ata_outb(ATA_IO_BASE + ATA_REG_COMMAND, ATA_CMD_FLUSH);
    ata_delay_400ns();

    if (ata_wait_not_busy(ATA_POLL_TIMEOUT) != 0) {
        return -1;
    }
    if (ata_inb(ATA_IO_BASE + ATA_REG_STATUS) & (ATA_SR_ERR | ATA_SR_DF)) {
        return -1;
    }
    return 0;
}