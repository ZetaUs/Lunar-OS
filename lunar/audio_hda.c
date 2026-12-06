#include "audio_hda.h"

typedef unsigned char hda_u8;
typedef unsigned short hda_u16;
typedef unsigned int hda_u32;
typedef unsigned long long hda_u64;

#define HDA_PCI_CONFIG_ADDR 0x0CF8U
#define HDA_PCI_CONFIG_DATA 0x0CFCU
#define HDA_PCI_CLASS_AUDIO 0x04U
#define HDA_PCI_SUBCLASS_HDA 0x03U

#define HDA_REG_GCAP 0x00U
#define HDA_REG_GCTL 0x08U
#define HDA_REG_STATESTS 0x0EU
#define HDA_REG_INTCTL 0x20U
#define HDA_REG_CORBLBASE 0x40U
#define HDA_REG_CORBUBASE 0x44U
#define HDA_REG_CORBWP 0x48U
#define HDA_REG_CORBRP 0x4AU
#define HDA_REG_CORBCTL 0x4CU
#define HDA_REG_CORBSIZE 0x4EU
#define HDA_REG_RIRBLBASE 0x50U
#define HDA_REG_RIRBUBASE 0x54U
#define HDA_REG_RIRBWP 0x58U
#define HDA_REG_RINTCNT 0x5AU
#define HDA_REG_RIRBCTL 0x5CU
#define HDA_REG_RIRBSIZE 0x5EU

#define HDA_CODEC_TIMEOUT 1000000U
#define HDA_RING_MAX 256U
#define HDA_WCAP_OUT_AMP (1U << 2)
#define HDA_WCAP_TYPE_MASK (0x0FU << 20)
#define HDA_WCAP_TYPE_SHIFT 20U
#define HDA_WIDGET_BEEP 7U
#define HDA_VERB_GET_PARAMETER 0xF00U
#define HDA_VERB_SET_AMP_GAIN_MUTE 0x03U
#define HDA_VERB_SET_POWER_STATE 0x705U
#define HDA_VERB_SET_BEEP_CONTROL 0x70AU

struct hda_rirb_entry {
    hda_u32 response;
    hda_u32 extended;
};

static volatile hda_u8 *hda_registers;
static hda_u32 hda_corb[HDA_RING_MAX] __attribute__((aligned(128)));
static struct hda_rirb_entry hda_rirb[HDA_RING_MAX]
    __attribute__((aligned(128)));
static hda_u32 hda_corb_entries;
static hda_u32 hda_rirb_entries;
static hda_u32 hda_corb_wp;
static hda_u32 hda_codec;
static hda_u32 hda_beep_node;
static hda_u32 hda_beep_amp_steps;
static unsigned int hda_volume_percent;
static int hda_initialized;

static inline void hda_outl(hda_u16 port, hda_u32 value)
{
    __asm__ __volatile__("outl %0, %w1" : : "a"(value), "Nd"(port));
}

static inline hda_u16 hda_inw(hda_u16 port)
{
    hda_u16 value;
    __asm__ __volatile__("inw %w1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline hda_u32 hda_inl(hda_u16 port)
{
    hda_u32 value;
    __asm__ __volatile__("inl %w1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void hda_outw(hda_u16 port, hda_u16 value)
{
    __asm__ __volatile__("outw %0, %w1" : : "a"(value), "Nd"(port));
}

static hda_u32 hda_pci_read(hda_u8 bus, hda_u8 device,
                            hda_u8 function, hda_u8 offset)
{
    hda_u32 address = 0x80000000U |
        ((hda_u32)bus << 16) | ((hda_u32)device << 11) |
        ((hda_u32)function << 8) | ((hda_u32)offset & 0xFCU);
    hda_outl(HDA_PCI_CONFIG_ADDR, address);
    return hda_inl(HDA_PCI_CONFIG_DATA);
}

static void hda_pci_write_command(hda_u8 bus, hda_u8 device,
                                  hda_u8 function, hda_u16 command)
{
    hda_u32 address = 0x80000000U |
        ((hda_u32)bus << 16) | ((hda_u32)device << 11) |
        ((hda_u32)function << 8) | 0x04U;
    hda_outl(HDA_PCI_CONFIG_ADDR, address);
    hda_outw(HDA_PCI_CONFIG_DATA, command);
}

static int hda_find_controller(void)
{
    hda_u32 bus, device, function;

    for (bus = 0; bus < 256U; ++bus) {
        for (device = 0; device < 32U; ++device) {
            for (function = 0; function < 8U; ++function) {
                hda_u32 id = hda_pci_read((hda_u8)bus, (hda_u8)device,
                                           (hda_u8)function, 0x00U);
                hda_u32 class_code;
                hda_u32 bar0;
                hda_u32 bar_type;
                hda_u64 base;
                hda_u16 command;

                if ((id & 0xFFFFU) == 0xFFFFU) {
                    if (function == 0U) {
                        break;
                    }
                    continue;
                }
                class_code = hda_pci_read((hda_u8)bus, (hda_u8)device,
                                           (hda_u8)function, 0x08U);
                if (((class_code >> 24) & 0xFFU) != HDA_PCI_CLASS_AUDIO ||
                    ((class_code >> 16) & 0xFFU) != HDA_PCI_SUBCLASS_HDA) {
                    continue;
                }

                bar0 = hda_pci_read((hda_u8)bus, (hda_u8)device,
                                    (hda_u8)function, 0x10U);
                if (bar0 & 1U) {
                    continue;
                }
                bar_type = (bar0 >> 1) & 3U;
                if (bar_type != 0U && bar_type != 2U) {
                    continue;
                }
                base = (hda_u64)(bar0 & 0xFFFFFFF0U);
                if (bar_type == 2U) {
                    hda_u32 high = hda_pci_read(
                        (hda_u8)bus, (hda_u8)device,
                        (hda_u8)function, 0x14U);
                    base |= (hda_u64)high << 32;
                }
                if (base == 0U || base >= 0x100000000ULL) {
                    continue;
                }

                command = (hda_u16)hda_pci_read(
                    (hda_u8)bus, (hda_u8)device,
                    (hda_u8)function, 0x04U);
                command |= (1U << 1) | (1U << 2);
                hda_pci_write_command((hda_u8)bus, (hda_u8)device,
                                      (hda_u8)function, command);
                hda_registers = (volatile hda_u8 *)(hda_u64)base;
                return 1;
            }
        }
    }
    return 0;
}

static inline hda_u8 hda_read8(hda_u32 offset)
{
    return hda_registers[offset];
}

static inline hda_u16 hda_read16(hda_u32 offset)
{
    return *(volatile hda_u16 *)(hda_registers + offset);
}

static inline hda_u32 hda_read32(hda_u32 offset)
{
    return *(volatile hda_u32 *)(hda_registers + offset);
}

static inline void hda_write8(hda_u32 offset, hda_u8 value)
{
    hda_registers[offset] = value;
}

static inline void hda_write16(hda_u32 offset, hda_u16 value)
{
    *(volatile hda_u16 *)(hda_registers + offset) = value;
}

static inline void hda_write32(hda_u32 offset, hda_u32 value)
{
    *(volatile hda_u32 *)(hda_registers + offset) = value;
}

static int hda_reset_controller(void)
{
    hda_u32 i;
    hda_u32 control = hda_read32(HDA_REG_GCTL);

    hda_write32(HDA_REG_GCTL, control & ~1U);
    for (i = 0; i < HDA_CODEC_TIMEOUT; ++i) {
        if ((hda_read32(HDA_REG_GCTL) & 1U) == 0U) {
            break;
        }
    }
    if (i == HDA_CODEC_TIMEOUT) {
        return 0;
    }

    hda_write32(HDA_REG_GCTL, hda_read32(HDA_REG_GCTL) | 1U);
    for (i = 0; i < HDA_CODEC_TIMEOUT; ++i) {
        if ((hda_read32(HDA_REG_GCTL) & 1U) != 0U) {
            break;
        }
    }
    if (i == HDA_CODEC_TIMEOUT) {
        return 0;
    }
    hda_write32(HDA_REG_INTCTL, 0);
    return 1;
}

static hda_u32 hda_ring_size(hda_u32 offset, hda_u32 *field)
{
    hda_u8 size_register = hda_read8(offset);
    hda_u8 capabilities = size_register & 0x70U;

    if (capabilities & 0x40U) {
        *field = 2U;
        return 256U;
    }
    if (capabilities & 0x20U) {
        *field = 1U;
        return 16U;
    }
    if (capabilities & 0x10U) {
        *field = 0U;
        return 2U;
    }
    return 0U;
}

static int hda_setup_rings(void)
{
    hda_u32 field;
    hda_u32 i;
    hda_u64 corb_address = (hda_u64)&hda_corb[0];
    hda_u64 rirb_address = (hda_u64)&hda_rirb[0];

    if (corb_address >= 0x100000000ULL ||
        rirb_address >= 0x100000000ULL) {
        return 0;
    }
    hda_corb_entries = hda_ring_size(HDA_REG_CORBSIZE, &field);
    if (hda_corb_entries == 0U) {
        return 0;
    }
    hda_write8(HDA_REG_CORBCTL, 0);
    hda_write32(HDA_REG_CORBLBASE, (hda_u32)corb_address);
    hda_write32(HDA_REG_CORBUBASE, (hda_u32)(corb_address >> 32));
    hda_write8(HDA_REG_CORBSIZE,
               (hda_read8(HDA_REG_CORBSIZE) & 0xF0U) | (hda_u8)field);
    hda_write16(HDA_REG_CORBRP, 0x8000U);
    for (i = 0; i < HDA_CODEC_TIMEOUT; ++i) {
        if ((hda_read16(HDA_REG_CORBRP) & 0x8000U) == 0U) {
            break;
        }
    }
    if (i == HDA_CODEC_TIMEOUT) {
        return 0;
    }
    hda_write16(HDA_REG_CORBRP, 0);
    hda_write16(HDA_REG_CORBWP, 0);
    hda_corb_wp = 0;

    hda_rirb_entries = hda_ring_size(HDA_REG_RIRBSIZE, &field);
    if (hda_rirb_entries == 0U) {
        return 0;
    }
    hda_write8(HDA_REG_RIRBCTL, 0);
    hda_write32(HDA_REG_RIRBLBASE, (hda_u32)rirb_address);
    hda_write32(HDA_REG_RIRBUBASE, (hda_u32)(rirb_address >> 32));
    hda_write8(HDA_REG_RIRBSIZE,
               (hda_read8(HDA_REG_RIRBSIZE) & 0xF0U) | (hda_u8)field);
    hda_write16(HDA_REG_RIRBWP, 0x8000U);
    for (i = 0; i < HDA_CODEC_TIMEOUT; ++i) {
        if ((hda_read16(HDA_REG_RIRBWP) & 0x8000U) == 0U) {
            break;
        }
    }
    if (i == HDA_CODEC_TIMEOUT) {
        return 0;
    }
    hda_write16(HDA_REG_RIRBWP, 0);
    hda_write16(HDA_REG_RINTCNT, 1);
    hda_write8(HDA_REG_CORBCTL, 1U);
    hda_write8(HDA_REG_RIRBCTL, 1U);
    return 1;
}

static int hda_submit_command(hda_u32 command, hda_u32 *response)
{
    hda_u32 i;
    hda_u32 next;
    hda_u32 previous_rirb;

    next = (hda_corb_wp + 1U) % hda_corb_entries;
    for (i = 0; i < HDA_CODEC_TIMEOUT; ++i) {
        if ((hda_read16(HDA_REG_CORBRP) & 0xFFU) != next) {
            break;
        }
    }
    if (i == HDA_CODEC_TIMEOUT) {
        return 0;
    }

    previous_rirb = hda_read16(HDA_REG_RIRBWP) & 0xFFU;
    hda_corb[next] = command;
    __asm__ __volatile__("" : : : "memory");
    hda_corb_wp = next;
    hda_write16(HDA_REG_CORBWP, (hda_u16)next);

    for (i = 0; i < HDA_CODEC_TIMEOUT; ++i) {
        hda_u32 pointer = hda_read16(HDA_REG_RIRBWP) & 0xFFU;
        if (pointer != previous_rirb) {
            if (pointer >= hda_rirb_entries) {
                return 0;
            }
            __asm__ __volatile__("" : : : "memory");
            *response = hda_rirb[pointer].response;
            return 1;
        }
    }
    return 0;
}

static int hda_verb(hda_u32 codec, hda_u32 node, hda_u32 verb,
                    hda_u32 parameter, hda_u32 *response)
{
    hda_u32 command = (codec << 28) | (node << 20) |
                      ((verb & 0x0FFFU) << 8) | (parameter & 0xFFU);
    return hda_submit_command(command, response);
}

static int hda_amp_verb(hda_u32 codec, hda_u32 node,
                        hda_u32 parameter, hda_u32 *response)
{
    hda_u32 command = (codec << 28) | (node << 20) |
                      (HDA_VERB_SET_AMP_GAIN_MUTE << 16) |
                      (parameter & 0xFFFFU);
    return hda_submit_command(command, response);
}

static int hda_get_parameter(hda_u32 codec, hda_u32 node,
                             hda_u32 parameter, hda_u32 *value)
{
    return hda_verb(codec, node, HDA_VERB_GET_PARAMETER,
                    parameter, value);
}

static void hda_set_beep_volume(void)
{
    hda_u32 response;
    hda_u32 gain = 0;
    hda_u32 parameter;

    if (!hda_initialized || hda_beep_amp_steps == 0U) {
        return;
    }
    if (hda_volume_percent > 100U) {
        hda_volume_percent = 100U;
    }
    gain = (hda_volume_percent * hda_beep_amp_steps + 50U) / 100U;
    parameter = 0xB000U | (gain & 0x7FU);
    if (hda_volume_percent == 0U) {
        parameter |= 0x80U;
    }
    hda_amp_verb(hda_codec, hda_beep_node, parameter, &response);
}

int audio_hda_init(void)
{
    hda_u32 codec_mask;
    hda_u32 codec;

    hda_initialized = 0;
    hda_registers = 0;
    hda_volume_percent = 50U;
    hda_beep_node = 0;
    hda_beep_amp_steps = 0;

    if (!hda_find_controller() || !hda_reset_controller()) {
        return 0;
    }
    codec_mask = hda_read16(HDA_REG_STATESTS);
    if (codec_mask == 0U || !hda_setup_rings()) {
        return 0;
    }

    for (codec = 0; codec < 15U; ++codec) {
        hda_u32 root_range;
        hda_u32 fg_index;
        hda_u32 fg_start;
        hda_u32 fg_count;

        if ((codec_mask & (1U << codec)) == 0U) {
            continue;
        }
        if (!hda_get_parameter(codec, 0, 0x04U, &root_range)) {
            continue;
        }
        fg_start = (root_range >> 16) & 0xFFU;
        fg_count = root_range & 0xFFU;
        for (fg_index = 0; fg_index < fg_count; ++fg_index) {
            hda_u32 function_group = fg_start + fg_index;
            hda_u32 function_type;
            hda_u32 widget_range;
            hda_u32 widget_start;
            hda_u32 widget_count;
            hda_u32 widget_index;

            if (!hda_get_parameter(codec, function_group, 0x05U,
                                   &function_type) ||
                (function_type & 0xFFU) != 0x01U) {
                continue;
            }
            if (!hda_verb(codec, function_group,
                          HDA_VERB_SET_POWER_STATE, 0, &function_type) ||
                !hda_get_parameter(codec, function_group, 0x04U,
                                   &widget_range)) {
                continue;
            }
            widget_start = (widget_range >> 16) & 0xFFU;
            widget_count = widget_range & 0xFFU;
            for (widget_index = 0; widget_index < widget_count;
                 ++widget_index) {
                hda_u32 node = widget_start + widget_index;
                hda_u32 widget_caps;
                hda_u32 amp_caps;

                if (!hda_get_parameter(codec, node, 0x09U,
                                       &widget_caps) ||
                    ((widget_caps & HDA_WCAP_TYPE_MASK) >>
                     HDA_WCAP_TYPE_SHIFT) != HDA_WIDGET_BEEP) {
                    continue;
                }
                hda_codec = codec;
                hda_beep_node = node;
                if (widget_caps & HDA_WCAP_OUT_AMP) {
                    if (hda_get_parameter(codec, node, 0x12U, &amp_caps)) {
                        hda_beep_amp_steps = (amp_caps >> 8) & 0x7FU;
                    }
                }
                hda_initialized = 1;
                hda_verb(hda_codec, hda_beep_node,
                         HDA_VERB_SET_POWER_STATE, 0, &function_type);
                hda_set_beep_volume();
                audio_hda_beep_stop();
                return 1;
            }
        }
    }
    return 0;
}

void audio_hda_set_volume(unsigned int percent)
{
    hda_volume_percent = percent > 100U ? 100U : percent;
    hda_set_beep_volume();
    if (hda_initialized && hda_volume_percent == 0U) {
        audio_hda_beep_stop();
    }
}

int audio_hda_beep_start(unsigned int frequency_code)
{
    hda_u32 response;

    if (!hda_initialized || hda_volume_percent == 0U) {
        return 0;
    }
    hda_set_beep_volume();
    if (!hda_verb(hda_codec, hda_beep_node,
                  HDA_VERB_SET_BEEP_CONTROL,
                  0x80U | (frequency_code & 0x7FU), &response)) {
        return 0;
    }
    return 1;
}

void audio_hda_beep_stop(void)
{
    hda_u32 response;

    if (hda_initialized) {
        hda_verb(hda_codec, hda_beep_node,
                 HDA_VERB_SET_BEEP_CONTROL, 0, &response);
    }
}
