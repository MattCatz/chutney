/*
 * SigmaStar SSD202D (infinity2m) as on the Miyoo Mini Plus.
 *
 * Everything unmodelled is the "ssd202d-unimp" catch-all, which reads back
 * what was written, since the vendor kernel spins until registers read back.
 * Addresses and the release protocol are the vendor kernel's (drivers/sstar,
 * arch/arm/mach-sstar/infinity2m).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/units.h"
#include "exec/address-spaces.h"
#include "hw/sysbus.h"
#include "hw/boards.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "hw/arm/boot.h"
#include "hw/cpu/a15mpcore.h"
#include "hw/char/serial-mm.h"
#include "hw/ssi/ssi.h"
#include "hw/sd/sd.h"
#include "hw/i2c/i2c.h"
#include "hw/qdev-properties-system.h"
#include "sysemu/blockdev.h"
#include "sysemu/block-backend.h"
#include "sysemu/sysemu.h"
#include "hw/core/cpu.h"
#include "sysemu/qtest.h"
#include "target/arm/cpu-qom.h"

#define SSD202D_RAM_BASE        0x20000000
#define SSD202D_GIC_BASE        0x16000000
#define SSD202D_GIC_CPU_IF      0x16002000
#define SSD202D_RIU_BASE        0x1F000000
#define SSD202D_RIU_SIZE        0x00400000
#define SSD202D_BOOTROM_BASE    0x00000000
#define SSD202D_BOOTROM_SIZE    (64 * KiB)
/* 32 SGI/PPI, 32 ARM-internal SPIs, 64 SigmaStar IRQs, 32 SigmaStar FIQs */
#define SSD202D_NUM_IRQ         160
/* The DTS's arch_timer clock-frequency */
#define SSD202D_CNTFRQ          6000000

/*
 * UART0: a Synopsys DesignWare APB UART, its 16550 registers in RIU slots 8
 * bytes apart and DesignWare's USR in the slot of the 16550's scratch
 * register. The divisor the kernel sets is for base_baud 10800000.
 */
#define SSD202D_UART0_BASE      0x1F221000
#define SSD202D_UART_USR        0x38
#define SSD202D_UART_BAUDBASE   10800000
#define SSD202D_UART0_SPI       66

/*
 * Secondary release, RIU bank 0x1020 (16-bit registers at a 4-byte stride):
 * the kernel writes its entry point to 0x4c (high half) and 0x50 (low half),
 * 0xBABE to 0x58, then sends an SGI.
 */
#define SSD202D_SECOND_BASE     0x1F204000

/* ---- catch-all: logged, read-back registers ---------------------------- */

#define TYPE_SSD202D_UNIMP "ssd202d-unimp"
OBJECT_DECLARE_SIMPLE_TYPE(SSD202DUnimpState, SSD202D_UNIMP)

/*
 * Polling loops would fill the log, so repeats are collapsed: once the last
 * p accesses (p <= DEDUP_MAX_PERIOD) equal the p before them, further
 * accesses continuing the cycle are counted, not printed.
 */
#define DEDUP_MAX_PERIOD    8

typedef struct SSD202DAccess {
    bool write;
    hwaddr addr;
    unsigned size;
    uint64_t value;
} SSD202DAccess;

struct SSD202DUnimpState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    GHashTable *bytes;  /* address -> last byte written; unwritten reads 0 */
    GHashTable *reset_bytes;    /* what bytes holds after reset (riu-init) */
    char *riu_init;
    SSD202DAccess hist[2 * DEDUP_MAX_PERIOD];   /* newest last */
    unsigned nhist;
    unsigned period;        /* of the cycle being collapsed, 0 if none */
    uint64_t suppressed;    /* accesses not printed since it began */
};

/*
 * RIU registers are 16 bits at a 4-byte stride: bank = offset >> 9,
 * register = (offset & 0x1ff) >> 2, the odd byte is the high half. This is
 * the bank:register form riu_r/riu_w on the unit take.
 */
static void ssd202d_unimp_print(const SSD202DAccess *a)
{
    const char *dir = a->write ? "write" : "read ";

    if (a->addr >= SSD202D_RIU_BASE &&
        a->addr < SSD202D_RIU_BASE + SSD202D_RIU_SIZE) {
        hwaddr off = a->addr - SSD202D_RIU_BASE;
        qemu_log_mask(LOG_UNIMP, "riu %s 0x%08" HWADDR_PRIx
                      " bank 0x%04x reg 0x%02x%s size %u value 0x%0*" PRIx64 "\n",
                      dir, a->addr, (unsigned)(off >> 9),
                      (unsigned)((off & 0x1ff) >> 2), (off & 1) ? " hi" : "",
                      a->size, a->size * 2, a->value);
    } else {
        qemu_log_mask(LOG_UNIMP, "bus %s 0x%08" HWADDR_PRIx
                      " size %u value 0x%0*" PRIx64 "\n",
                      dir, a->addr, a->size, a->size * 2, a->value);
    }
}

static bool ssd202d_access_eq(const SSD202DAccess *a, const SSD202DAccess *b)
{
    return a->write == b->write && a->addr == b->addr &&
           a->size == b->size && a->value == b->value;
}

static void ssd202d_unimp_push(SSD202DUnimpState *s, const SSD202DAccess *a)
{
    if (s->nhist == ARRAY_SIZE(s->hist)) {
        memmove(&s->hist[0], &s->hist[1],
                sizeof(s->hist[0]) * (ARRAY_SIZE(s->hist) - 1));
        s->nhist--;
    }
    s->hist[s->nhist++] = *a;
}

static void ssd202d_unimp_end_cycle(SSD202DUnimpState *s)
{
    unsigned partial = s->suppressed % s->period;

    if (s->suppressed >= s->period) {
        qemu_log_mask(LOG_UNIMP, "-- previous %u line%s repeated %" PRIu64
                      " more times\n", s->period, s->period == 1 ? "" : "s",
                      s->suppressed / s->period);
    }
    for (unsigned i = s->nhist - partial; i < s->nhist; i++) {
        ssd202d_unimp_print(&s->hist[i]);
    }
    s->period = 0;
    s->suppressed = 0;
}

static void ssd202d_unimp_log(SSD202DUnimpState *s, bool write, hwaddr addr,
                              unsigned size, uint64_t value)
{
    SSD202DAccess a = { write, addr, size, value };

    if (!qemu_loglevel_mask(LOG_UNIMP)) {
        return;
    }
    if (s->period) {
        if (ssd202d_access_eq(&a, &s->hist[s->nhist - s->period])) {
            ssd202d_unimp_push(s, &a);
            s->suppressed++;
            if (s->suppressed % s->period == 0) {
                uint64_t n = s->suppressed / s->period;

                while (n >= 10 && n % 10 == 0) {
                    n /= 10;
                }
                if (n == 1 && s->suppressed / s->period >= 1000000) {
                    qemu_log_mask(LOG_UNIMP, "-- previous %u line%s repeated %"
                                  PRIu64 " times so far\n", s->period,
                                  s->period == 1 ? "" : "s",
                                  s->suppressed / s->period);
                }
            }
            return;
        }
        ssd202d_unimp_end_cycle(s);
    }
    ssd202d_unimp_print(&a);
    ssd202d_unimp_push(s, &a);
    for (unsigned p = 1; p <= DEDUP_MAX_PERIOD && 2 * p <= s->nhist; p++) {
        unsigned i;

        for (i = 0; i < p; i++) {
            if (!ssd202d_access_eq(&s->hist[s->nhist - 1 - i],
                                   &s->hist[s->nhist - 1 - i - p])) {
                break;
            }
        }
        if (i == p) {
            s->period = p;
            break;
        }
    }
}

static uint64_t ssd202d_unimp_read(void *opaque, hwaddr addr, unsigned size)
{
    SSD202DUnimpState *s = SSD202D_UNIMP(opaque);
    uint64_t value = 0;

    for (unsigned i = 0; i < size; i++) {
        gpointer b = g_hash_table_lookup(s->bytes, GSIZE_TO_POINTER(addr + i));
        value |= (uint64_t)GPOINTER_TO_SIZE(b) << (8 * i);
    }
    ssd202d_unimp_log(s, false, addr, size, value);
    return value;
}

static void ssd202d_unimp_write(void *opaque, hwaddr addr, uint64_t value,
                                unsigned size)
{
    SSD202DUnimpState *s = SSD202D_UNIMP(opaque);

    ssd202d_unimp_log(s, true, addr, size, value);
    for (unsigned i = 0; i < size; i++) {
        g_hash_table_insert(s->bytes, GSIZE_TO_POINTER(addr + i),
                            GSIZE_TO_POINTER((value >> (8 * i)) & 0xff));
    }
}

static const MemoryRegionOps ssd202d_unimp_ops = {
    .read = ssd202d_unimp_read,
    .write = ssd202d_unimp_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 4,
    .valid.min_access_size = 1,
    .valid.max_access_size = 8,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

/*
 * riu-init: registers as IPL and U-Boot leave them, one "bank register
 * value" per line in riu_r's numbering (hex; '#' comments, further words
 * ignored). They are the reset state, so a reboot restores them as the
 * bootloaders would.
 */
static void ssd202d_unimp_load(SSD202DUnimpState *s, Error **errp)
{
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;
    GError *err = NULL;

    if (!g_file_get_contents(s->riu_init, &text, NULL, &err)) {
        error_setg(errp, "riu-init: %s", err->message);
        g_error_free(err);
        return;
    }
    lines = g_strsplit(text, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        char *line = g_strstrip(lines[i]);
        unsigned bank, reg, value;
        hwaddr addr;

        if (!*line || *line == '#') {
            continue;
        }
        if (sscanf(line, "%x %x %x", &bank, &reg, &value) != 3 ||
            bank > 0x1fff || reg > 0x7f || value > 0xffff) {
            error_setg(errp, "riu-init: %s:%u: not \"bank register value\"",
                       s->riu_init, i + 1);
            return;
        }
        addr = SSD202D_RIU_BASE + (bank << 9) + (reg << 2);
        g_hash_table_insert(s->reset_bytes, GSIZE_TO_POINTER(addr),
                            GSIZE_TO_POINTER(value & 0xff));
        g_hash_table_insert(s->reset_bytes, GSIZE_TO_POINTER(addr + 1),
                            GSIZE_TO_POINTER(value >> 8));
    }
}

static void ssd202d_unimp_realize(DeviceState *dev, Error **errp)
{
    SSD202DUnimpState *s = SSD202D_UNIMP(dev);

    if (s->riu_init) {
        ssd202d_unimp_load(s, errp);
    }
}

static void ssd202d_unimp_reset(DeviceState *dev)
{
    SSD202DUnimpState *s = SSD202D_UNIMP(dev);
    GHashTableIter it;
    gpointer addr, byte;

    g_hash_table_remove_all(s->bytes);
    g_hash_table_iter_init(&it, s->reset_bytes);
    while (g_hash_table_iter_next(&it, &addr, &byte)) {
        g_hash_table_insert(s->bytes, addr, byte);
    }
    s->nhist = 0;
    s->period = 0;
    s->suppressed = 0;
}

static void ssd202d_unimp_init(Object *obj)
{
    SSD202DUnimpState *s = SSD202D_UNIMP(obj);

    s->bytes = g_hash_table_new(g_direct_hash, g_direct_equal);
    s->reset_bytes = g_hash_table_new(g_direct_hash, g_direct_equal);
    /* The whole 32-bit physical space; real regions sit above it. */
    memory_region_init_io(&s->iomem, obj, &ssd202d_unimp_ops, s,
                          TYPE_SSD202D_UNIMP, 4 * GiB);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
}

static void ssd202d_unimp_finalize(Object *obj)
{
    SSD202DUnimpState *s = SSD202D_UNIMP(obj);

    g_hash_table_destroy(s->bytes);
    g_hash_table_destroy(s->reset_bytes);
}

static Property ssd202d_unimp_properties[] = {
    DEFINE_PROP_STRING("riu-init", SSD202DUnimpState, riu_init),
    DEFINE_PROP_END_OF_LIST(),
};

static void ssd202d_unimp_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = ssd202d_unimp_realize;
    device_class_set_props(dc, ssd202d_unimp_properties);
    device_class_set_legacy_reset(dc, ssd202d_unimp_reset);
}

static const TypeInfo ssd202d_unimp_info = {
    .name = TYPE_SSD202D_UNIMP,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SSD202DUnimpState),
    .instance_init = ssd202d_unimp_init,
    .instance_finalize = ssd202d_unimp_finalize,
    .class_init = ssd202d_unimp_class_init,
};

/* Registers are 16 bits at a 4-byte stride; the upper half of a slot is 0. */
static uint64_t ssd202d_reg16_read(uint16_t *regs, hwaddr addr, unsigned size)
{
    unsigned sh = 8 * (addr & 3);

    return sh < 16 ? (regs[addr >> 2] >> sh) & MAKE_64BIT_MASK(0, 8 * size) : 0;
}

static uint16_t ssd202d_reg16_merge(uint16_t old, hwaddr addr, uint64_t value,
                                    unsigned size)
{
    unsigned sh = 8 * (addr & 3);
    uint32_t mask = MAKE_64BIT_MASK(0, 8 * size) << sh;

    return sh < 16 ? (old & ~mask) | ((value << sh) & mask) : old;
}

/* ---- main interrupt mux (main-intc) ------------------------------------ */

/*
 * DTS interrupt <0 n 4> under main-intc is GIC SPI n: n = 32..95 the 64 IRQ
 * lines (level), 96..127 the 32 FIQ lines (edge, latched until cleared).
 * SPIs 0..31 are the A7's own and go to the GIC directly.
 */
#define SSD202D_INTC_BASE       0x1F201300  /* bank 0x1009, register 0x40 */
#define SSD202D_INTC_IRQS       64
#define SSD202D_INTC_FIQS       32
#define SSD202D_INTC_LINES      (SSD202D_INTC_IRQS + SSD202D_INTC_FIQS)
#define SSD202D_INTC_FIRST_SPI  32

#define INTC_FIQ_MASK   0x04
#define INTC_FIQ_POL    0x08
#define INTC_FIQ_CLR    0x0c
#define INTC_IRQ_MASK   0x14
#define INTC_IRQ_POL    0x18
#define INTC_NREGS      0x20

#define TYPE_SSD202D_INTC "ssd202d-intc"
OBJECT_DECLARE_SIMPLE_TYPE(SSD202DIntcState, SSD202D_INTC)

struct SSD202DIntcState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    uint16_t regs[INTC_NREGS];
    bool level[SSD202D_INTC_LINES];
    bool fiq_latch[SSD202D_INTC_FIQS];
    qemu_irq out[SSD202D_INTC_LINES];
};

static bool ssd202d_intc_bit(SSD202DIntcState *s, unsigned reg, unsigned n)
{
    return s->regs[reg + n / 16] & (1 << (n % 16));
}

static void ssd202d_intc_update(SSD202DIntcState *s)
{
    for (unsigned i = 0; i < SSD202D_INTC_IRQS; i++) {
        bool active = s->level[i] ^ ssd202d_intc_bit(s, INTC_IRQ_POL, i);

        qemu_set_irq(s->out[i],
                     active && !ssd202d_intc_bit(s, INTC_IRQ_MASK, i));
    }
    for (unsigned i = 0; i < SSD202D_INTC_FIQS; i++) {
        qemu_set_irq(s->out[SSD202D_INTC_IRQS + i],
                     s->fiq_latch[i] && !ssd202d_intc_bit(s, INTC_FIQ_MASK, i));
    }
}

static void ssd202d_intc_set(void *opaque, int line, int level)
{
    SSD202DIntcState *s = SSD202D_INTC(opaque);

    if (line >= SSD202D_INTC_IRQS && s->level[line] != !!level) {
        unsigned i = line - SSD202D_INTC_IRQS;
        bool falling = ssd202d_intc_bit(s, INTC_FIQ_POL, i);

        if (!!level != falling) {
            s->fiq_latch[i] = true;
        }
    }
    s->level[line] = level;
    ssd202d_intc_update(s);
}

static uint64_t ssd202d_intc_read(void *opaque, hwaddr addr, unsigned size)
{
    return ssd202d_reg16_read(SSD202D_INTC(opaque)->regs, addr, size);
}

static void ssd202d_intc_write(void *opaque, hwaddr addr, uint64_t value,
                               unsigned size)
{
    SSD202DIntcState *s = SSD202D_INTC(opaque);
    unsigned reg = addr >> 2;
    uint16_t v = ssd202d_reg16_merge(s->regs[reg], addr, value, size);

    if (reg == INTC_FIQ_CLR || reg == INTC_FIQ_CLR + 1) {
        for (unsigned b = 0; b < 16; b++) {
            if (v & (1 << b)) {
                s->fiq_latch[(reg - INTC_FIQ_CLR) * 16 + b] = false;
            }
        }
        v = 0;
    }
    s->regs[reg] = v;
    ssd202d_intc_update(s);
}

static const MemoryRegionOps ssd202d_intc_ops = {
    .read = ssd202d_intc_read,
    .write = ssd202d_intc_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void ssd202d_intc_reset(DeviceState *dev)
{
    SSD202DIntcState *s = SSD202D_INTC(dev);

    memset(s->regs, 0, sizeof(s->regs));
    for (unsigned r = 0; r < SSD202D_INTC_IRQS / 16; r++) {
        s->regs[INTC_IRQ_MASK + r] = 0xffff;
    }
    for (unsigned r = 0; r < SSD202D_INTC_FIQS / 16; r++) {
        s->regs[INTC_FIQ_MASK + r] = 0xffff;
    }
    memset(s->fiq_latch, 0, sizeof(s->fiq_latch));
    ssd202d_intc_update(s);
}

static void ssd202d_intc_init(Object *obj)
{
    SSD202DIntcState *s = SSD202D_INTC(obj);

    memory_region_init_io(&s->iomem, obj, &ssd202d_intc_ops, s,
                          "ssd202d.intc", 4 * INTC_NREGS);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    qdev_init_gpio_in(DEVICE(obj), ssd202d_intc_set, SSD202D_INTC_LINES);
    qdev_init_gpio_out(DEVICE(obj), s->out, SSD202D_INTC_LINES);
}

static void ssd202d_intc_class_init(ObjectClass *klass, void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(klass), ssd202d_intc_reset);
}

static const TypeInfo ssd202d_intc_info = {
    .name = TYPE_SSD202D_INTC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SSD202DIntcState),
    .instance_init = ssd202d_intc_init,
    .class_init = ssd202d_intc_class_init,
};

static DeviceState *ssd202d_gic, *ssd202d_main_intc;

/* The input for DTS interrupt <0 spi 4>: main-intc's, or the GIC's below 32. */
static qemu_irq ssd202d_spi(unsigned spi)
{
    if (spi < SSD202D_INTC_FIRST_SPI) {
        return qdev_get_gpio_in(ssd202d_gic, spi);
    }
    return qdev_get_gpio_in(ssd202d_main_intc, spi - SSD202D_INTC_FIRST_SPI);
}

static void ssd202d_intc_create(void)
{
    DeviceState *dev = qdev_new(TYPE_SSD202D_INTC);

    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, SSD202D_INTC_BASE);
    for (unsigned i = 0; i < SSD202D_INTC_LINES; i++) {
        qdev_connect_gpio_out(dev, i, qdev_get_gpio_in(ssd202d_gic,
                                          SSD202D_INTC_FIRST_SPI + i));
    }
    ssd202d_main_intc = dev;
}

/* ---- UART: DesignWare USR over QEMU's 16550 --------------------------- */

#define UART_LSR_DR     0x01
#define UART_LSR_THRE   0x20
#define UART_LSR_TEMT   0x40
#define UART_FCR_FE     0x01

#define DW_USR_BUSY     0x01    /* character in transmission */
#define DW_USR_TFNF     0x02    /* TX FIFO not full */
#define DW_USR_TFE      0x04    /* TX FIFO empty */
#define DW_USR_RFNE     0x08    /* RX FIFO not empty */
#define DW_USR_RFF      0x10    /* RX FIFO full */

/*
 * QEMU's 16550 hands each character to the chardev at once, so the
 * transmitter is busy only while the backend holds characters back. Without
 * FIFOs, THR and RBR are one-deep.
 */
static uint64_t ssd202d_uart_usr_read(void *opaque, hwaddr addr,
                                      unsigned size)
{
    SerialState *s = &SERIAL_MM(opaque)->serial;
    bool fifo = s->fcr & UART_FCR_FE;
    uint64_t usr = 0;

    if (addr) {
        return 0;   /* the slot's unused upper bytes */
    }
    if (!(s->lsr & UART_LSR_TEMT)) {
        usr |= DW_USR_BUSY;
    }
    if (fifo ? !fifo8_is_full(&s->xmit_fifo) : (s->lsr & UART_LSR_THRE)) {
        usr |= DW_USR_TFNF;
    }
    if (s->lsr & UART_LSR_THRE) {
        usr |= DW_USR_TFE;
    }
    if (s->lsr & UART_LSR_DR) {
        usr |= DW_USR_RFNE;
    }
    if (fifo ? fifo8_is_full(&s->recv_fifo) : (s->lsr & UART_LSR_DR)) {
        usr |= DW_USR_RFF;
    }
    return usr;
}

static void ssd202d_uart_usr_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned size)
{
    qemu_log_mask(LOG_GUEST_ERROR, "ssd202d uart: write 0x%" PRIx64
                  " to read-only USR\n", value);
}

static const MemoryRegionOps ssd202d_uart_usr_ops = {
    .read = ssd202d_uart_usr_read,
    .write = ssd202d_uart_usr_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 1,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void ssd202d_uart_init(MemoryRegion *sysmem, hwaddr base, qemu_irq irq,
                              Chardev *chr)
{
    MemoryRegion *usr = g_new(MemoryRegion, 1);
    SerialMM *smm;

    smm = serial_mm_init(sysmem, base, 3, irq, SSD202D_UART_BAUDBASE, chr,
                         DEVICE_LITTLE_ENDIAN);
    memory_region_init_io(usr, OBJECT(smm), &ssd202d_uart_usr_ops, smm,
                          "ssd202d.uart.usr", 8);
    memory_region_add_subregion_overlap(sysmem, base + SSD202D_UART_USR, usr, 1);
}

/* ---- NOR flash: FSP and BDMA ------------------------------------------- */

/*
 * FSP page program (_HAL_PP_BDMAToFSP): with WBF_OUTSIDE enabled in mode 1,
 * the bytes a BDMA channel sent to the FSP go out in place of write-buffer
 * byte WBF_REPLACED.
 *
 * ISP is the byte interface mainline's spi-msc313-isp uses. Its transfers
 * are done at once, so the ready flags always read 1.
 *
 * BDMA from SPI is a READ (0x03) here: the silicon issues whatever read
 * command QSPI selects, for the same bytes. Paths the kernel is not seen to
 * use are logged and left undone, so the guest times out instead of reading
 * nothing. msys_dma_fill (mi_sys clearing MMA memory) sleeps until a
 * channel's INT_EN interrupt.
 */
#define SSD202D_FSP_BASE        0x1F002D80  /* bank 0x0016, register 0x60 */
#define SSD202D_ISP_BASE        0x1F001000  /* bank 0x0008 */
#define SSD202D_BDMA_BASE       0x1F200400  /* bank 0x1002 */
#define SSD202D_BDMA_CHANNELS   4
static const unsigned ssd202d_bdma_spi[SSD202D_BDMA_CHANNELS] = { 72, 73, 93, 94 };

#define FSP_WBF         0x00    /* registers 0x60-0x64, two bytes each */
#define FSP_RBF         0x05    /* registers 0x65-0x69 */
#define FSP_BUF_BYTES   10
#define FSP_WBF_SIZE    0x0a    /* a nibble per command */
#define FSP_RBF_SIZE    0x0b
#define FSP_CTRL        0x0c
#define   FSP_CTRL_RDSR_SEL(c)  (((c) >> 11) & 3)
#define   FSP_CTRL_FSCHK        (1 << 13)
#define   FSP_CTRL_3RDCMD       (1 << 14)
#define   FSP_CTRL_2NDCMD       (1 << 15)
#define FSP_TRIGGER     0x0d
#define FSP_DONE        0x0e
#define FSP_DONE_CLR    0x0f
#define FSP_WBF_SIZE_OUTSIDE 0x18   /* bytes BDMA feeds in */
#define FSP_WBF_OUTSIDE 0x19    /* write buffer fed by BDMA (page program) */
#define   FSP_WBF_REPLACED(v)   ((v) & 0xff)
#define   FSP_WBF_MODE(v)       (((v) >> 8) & 0xf)
#define   FSP_WBF_OUTSIDE_EN    (1 << 12)
#define FSP_PAGE        256
#define FSP_NREGS       0x20

#define ISP_WDATA       0x04    /* byte to send [7:0] */
#define ISP_RDATA       0x05    /* byte received [7:0] */
#define ISP_CECLR       0x08    /* bit 0: chip select high */
#define ISP_RDREQ       0x0c    /* bit 0: receive a byte */
#define ISP_RD_DATARDY  0x15
#define ISP_WR_DATARDY  0x16
#define ISP_NREGS       0x100

#define BDMA_CTRL       0x0     /* bit 0: trigger */
#define BDMA_STATUS     0x1     /* write 1 to clear */
#define   BDMA_INT              (1 << 2)
#define   BDMA_DONE             (1 << 3)
#define BDMA_SEL        0x2     /* source [3:0], destination [11:8] */
#define   BDMA_SEL_MIU          0   /* and 1: MIU/IMI by BDMA_CFG_PORTS */
#define   BDMA_SEL_FILL         4
#define   BDMA_SEL_SPI          5
#define   BDMA_SEL_FSP          0xb     /* destination: the FSP's page buffer */
#define BDMA_CFG        0x3
#define   BDMA_CFG_DEC          (1 << 0)
#define   BDMA_CFG_INT_EN       (1 << 1)
#define   BDMA_CFG_PORTS(c)     (((c) >> 12) & 0xf)     /* 0: both MIU0 */
#define BDMA_SRC        0x4     /* and 0x5 */
#define BDMA_DST        0x6
#define BDMA_SIZE       0x8
#define BDMA_PATTERN    0xa
#define BDMA_NREGS      0x10

#define TYPE_SSD202D_FLASH "ssd202d-flash"
OBJECT_DECLARE_SIMPLE_TYPE(SSD202DFlashState, SSD202D_FLASH)

struct SSD202DFlashState {
    SysBusDevice parent_obj;
    MemoryRegion fsp_io;
    MemoryRegion bdma_io;
    MemoryRegion isp_io;
    uint16_t fsp[FSP_NREGS];
    uint16_t isp[ISP_NREGS];
    bool isp_cs;    /* ISP holds the chip select low */
    uint16_t bdma[SSD202D_BDMA_CHANNELS][BDMA_NREGS];
    SSIBus *spi;
    qemu_irq cs;    /* the flash's chip select, active low */
    qemu_irq bdma_irq[SSD202D_BDMA_CHANNELS];
    uint8_t page[FSP_PAGE];     /* what BDMA last sent to the FSP */
    unsigned page_len;
};

static uint8_t ssd202d_fsp_byte(SSD202DFlashState *s, unsigned buf, unsigned i)
{
    return s->fsp[buf + i / 2] >> (8 * (i & 1));
}

static void ssd202d_fsp_set_byte(SSD202DFlashState *s, unsigned buf,
                                 unsigned i, uint8_t v)
{
    unsigned sh = 8 * (i & 1);

    s->fsp[buf + i / 2] = (s->fsp[buf + i / 2] & ~(0xff << sh)) | (v << sh);
}

/* replace: the write-buffer byte the BDMA page goes out in place of, or -1 */
static void ssd202d_fsp_command(SSD202DFlashState *s, unsigned w, unsigned wn,
                                unsigned r, unsigned rn, int replace)
{
    qemu_set_irq(s->cs, 0);
    for (unsigned i = 0; i < wn && w + i < FSP_BUF_BYTES; i++) {
        if ((int)(w + i) == replace) {
            unsigned n = MIN(s->fsp[FSP_WBF_SIZE_OUTSIDE], s->page_len);

            for (unsigned j = 0; j < n; j++) {
                ssi_transfer(s->spi, s->page[j]);
            }
            continue;
        }
        ssi_transfer(s->spi, ssd202d_fsp_byte(s, FSP_WBF, w + i));
    }
    for (unsigned i = 0; i < rn && r + i < FSP_BUF_BYTES; i++) {
        ssd202d_fsp_set_byte(s, FSP_RBF, r + i, ssi_transfer(s->spi, 0));
    }
    qemu_set_irq(s->cs, 1);
    s->isp_cs = false;
}

static void ssd202d_fsp_fire(SSD202DFlashState *s)
{
    uint16_t ctrl = s->fsp[FSP_CTRL];
    bool on[3] = { true, ctrl & FSP_CTRL_2NDCMD, ctrl & FSP_CTRL_3RDCMD };
    uint16_t outside = s->fsp[FSP_WBF_OUTSIDE];
    int replace = -1;
    unsigned w = 0, r = 0;

    if (outside & FSP_WBF_OUTSIDE_EN) {
        if (FSP_WBF_MODE(outside) != 1) {
            qemu_log_mask(LOG_UNIMP, "ssd202d fsp: outside write buffer, "
                          "mode %u\n", FSP_WBF_MODE(outside));
            return;
        }
        replace = FSP_WBF_REPLACED(outside);
    }
    for (unsigned c = 0; c < 3; c++) {
        unsigned wn = (s->fsp[FSP_WBF_SIZE] >> (4 * c)) & 0xf;
        unsigned rn = (s->fsp[FSP_RBF_SIZE] >> (4 * c)) & 0xf;
        bool poll = (ctrl & FSP_CTRL_FSCHK) && FSP_CTRL_RDSR_SEL(ctrl) == c;
        unsigned tries = 0;

        if (!on[c]) {
            continue;
        }
        do {
            ssd202d_fsp_command(s, w, wn, r, rn, replace);
        } while (poll && rn && (ssd202d_fsp_byte(s, FSP_RBF, r) & 1) &&
                 ++tries < 1000000);
        w += wn;
        r += rn;
    }
    s->fsp[FSP_DONE] |= 1;
}

static uint64_t ssd202d_fsp_read(void *opaque, hwaddr addr, unsigned size)
{
    return ssd202d_reg16_read(SSD202D_FLASH(opaque)->fsp, addr, size);
}

static void ssd202d_fsp_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
    SSD202DFlashState *s = SSD202D_FLASH(opaque);
    unsigned reg = addr >> 2;
    uint16_t v = ssd202d_reg16_merge(s->fsp[reg], addr, value, size);

    switch (reg) {
    case FSP_TRIGGER:
        if (v & 1) {
            ssd202d_fsp_fire(s);
        }
        break;
    case FSP_DONE:
        break;      /* read-only */
    case FSP_DONE_CLR:
        if (v & 1) {
            s->fsp[FSP_DONE] &= ~1;
        }
        break;
    default:
        s->fsp[reg] = v;
    }
}

static const MemoryRegionOps ssd202d_fsp_ops = {
    .read = ssd202d_fsp_read,
    .write = ssd202d_fsp_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void ssd202d_isp_select(SSD202DFlashState *s, bool on)
{
    if (s->isp_cs != on) {
        s->isp_cs = on;
        qemu_set_irq(s->cs, !on);
    }
}

static uint64_t ssd202d_isp_read(void *opaque, hwaddr addr, unsigned size)
{
    SSD202DFlashState *s = SSD202D_FLASH(opaque);
    uint16_t v[1] = { s->isp[addr >> 2] };

    switch (addr >> 2) {
    case ISP_RD_DATARDY:
    case ISP_WR_DATARDY:
        v[0] |= 1;
        break;
    }
    return ssd202d_reg16_read(v, addr & 3, size);
}

static void ssd202d_isp_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
    SSD202DFlashState *s = SSD202D_FLASH(opaque);
    unsigned reg = addr >> 2;
    uint16_t v = ssd202d_reg16_merge(s->isp[reg], addr, value, size);

    s->isp[reg] = v;
    switch (reg) {
    case ISP_WDATA:
        ssd202d_isp_select(s, true);
        ssi_transfer(s->spi, v & 0xff);
        break;
    case ISP_RDREQ:
        if (v & 1) {
            ssd202d_isp_select(s, true);
            s->isp[ISP_RDATA] = ssi_transfer(s->spi, 0xff) & 0xff;
        }
        s->isp[reg] = 0;
        break;
    case ISP_CECLR:
        if (v & 1) {
            ssd202d_isp_select(s, false);
        }
        s->isp[reg] = 0;
        break;
    }
}

static const MemoryRegionOps ssd202d_isp_ops = {
    .read = ssd202d_isp_read,
    .write = ssd202d_isp_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void ssd202d_bdma_update(SSD202DFlashState *s, unsigned ch)
{
    qemu_set_irq(s->bdma_irq[ch], !!(s->bdma[ch][BDMA_STATUS] & BDMA_INT));
}

static void ssd202d_bdma_run(SSD202DFlashState *s, unsigned ch)
{
    uint16_t *r = s->bdma[ch];
    unsigned src_sel = r[BDMA_SEL] & 0xf, dst_sel = (r[BDMA_SEL] >> 8) & 0xf;
    uint32_t src = r[BDMA_SRC] | (uint32_t)r[BDMA_SRC + 1] << 16;
    uint32_t dst = r[BDMA_DST] | (uint32_t)r[BDMA_DST + 1] << 16;
    uint32_t size = r[BDMA_SIZE] | (uint32_t)r[BDMA_SIZE + 1] << 16;
    uint32_t pattern = r[BDMA_PATTERN] | (uint32_t)r[BDMA_PATTERN + 1] << 16;
    uint8_t buf[4096];

    if ((r[BDMA_CFG] & BDMA_CFG_DEC) || BDMA_CFG_PORTS(r[BDMA_CFG]) ||
        (dst_sel > 1 && dst_sel != BDMA_SEL_FSP) ||
        (dst_sel == BDMA_SEL_FSP && src_sel > 1) ||
        (src_sel > 1 && src_sel != BDMA_SEL_FILL && src_sel != BDMA_SEL_SPI)) {
        qemu_log_mask(LOG_UNIMP, "ssd202d bdma%u: sel 0x%04x cfg 0x%04x "
                      "src 0x%08x dst 0x%08x size 0x%x\n", ch, r[BDMA_SEL],
                      r[BDMA_CFG], src, dst, size);
        return;
    }
    if (dst_sel == BDMA_SEL_FSP) {
        s->page_len = MIN(size, FSP_PAGE);
        address_space_read(&address_space_memory, SSD202D_RAM_BASE + src,
                           MEMTXATTRS_UNSPECIFIED, s->page, s->page_len);
        size = 0;
    }
    if (src_sel == BDMA_SEL_SPI) {
        qemu_set_irq(s->cs, 0);
        ssi_transfer(s->spi, 0x03);
        ssi_transfer(s->spi, (src >> 16) & 0xff);
        ssi_transfer(s->spi, (src >> 8) & 0xff);
        ssi_transfer(s->spi, src & 0xff);
    }
    for (uint32_t done = 0; done < size; ) {
        uint32_t n = MIN(size - done, sizeof(buf));

        switch (src_sel) {
        case BDMA_SEL_SPI:
            for (uint32_t i = 0; i < n; i++) {
                buf[i] = ssi_transfer(s->spi, 0);
            }
            break;
        case BDMA_SEL_FILL:
            for (uint32_t i = 0; i < n; i++) {
                buf[i] = pattern >> (8 * ((done + i) & 3));
            }
            break;
        default:
            address_space_read(&address_space_memory,
                               SSD202D_RAM_BASE + src + done,
                               MEMTXATTRS_UNSPECIFIED, buf, n);
        }
        address_space_write(&address_space_memory, SSD202D_RAM_BASE + dst + done,
                            MEMTXATTRS_UNSPECIFIED, buf, n);
        done += n;
    }
    if (src_sel == BDMA_SEL_SPI) {
        qemu_set_irq(s->cs, 1);
        s->isp_cs = false;
    }
    r[BDMA_STATUS] |= BDMA_DONE;
    if (r[BDMA_CFG] & BDMA_CFG_INT_EN) {
        r[BDMA_STATUS] |= BDMA_INT;
        ssd202d_bdma_update(s, ch);
    }
}

static uint64_t ssd202d_bdma_read(void *opaque, hwaddr addr, unsigned size)
{
    SSD202DFlashState *s = SSD202D_FLASH(opaque);

    return ssd202d_reg16_read(s->bdma[addr / (4 * BDMA_NREGS)],
                              addr % (4 * BDMA_NREGS), size);
}

static void ssd202d_bdma_write(void *opaque, hwaddr addr, uint64_t value,
                               unsigned size)
{
    SSD202DFlashState *s = SSD202D_FLASH(opaque);
    unsigned ch = addr / (4 * BDMA_NREGS);
    hwaddr off = addr % (4 * BDMA_NREGS);
    unsigned reg = off >> 2;
    uint16_t *r = s->bdma[ch];
    uint16_t v = ssd202d_reg16_merge(r[reg], off, value, size);

    switch (reg) {
    case BDMA_CTRL:
        r[reg] = v & ~1;
        if (v & 1) {
            ssd202d_bdma_run(s, ch);
        }
        break;
    case BDMA_STATUS:
        r[reg] &= ~ssd202d_reg16_merge(0, off, value, size);
        ssd202d_bdma_update(s, ch);
        break;
    default:
        r[reg] = v;
    }
}

static const MemoryRegionOps ssd202d_bdma_ops = {
    .read = ssd202d_bdma_read,
    .write = ssd202d_bdma_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void ssd202d_flash_reset(DeviceState *dev)
{
    SSD202DFlashState *s = SSD202D_FLASH(dev);

    memset(s->fsp, 0, sizeof(s->fsp));
    memset(s->isp, 0, sizeof(s->isp));
    memset(s->bdma, 0, sizeof(s->bdma));
    s->isp_cs = false;
    for (unsigned ch = 0; ch < SSD202D_BDMA_CHANNELS; ch++) {
        ssd202d_bdma_update(s, ch);
    }
    qemu_set_irq(s->cs, 1);
}

static void ssd202d_flash_init(Object *obj)
{
    SSD202DFlashState *s = SSD202D_FLASH(obj);

    memory_region_init_io(&s->fsp_io, obj, &ssd202d_fsp_ops, s,
                          "ssd202d.fsp", 4 * FSP_NREGS);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->fsp_io);
    memory_region_init_io(&s->bdma_io, obj, &ssd202d_bdma_ops, s,
                          "ssd202d.bdma", 4 * BDMA_NREGS * SSD202D_BDMA_CHANNELS);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->bdma_io);
    memory_region_init_io(&s->isp_io, obj, &ssd202d_isp_ops, s,
                          "ssd202d.isp", 4 * ISP_NREGS);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->isp_io);
    for (unsigned ch = 0; ch < SSD202D_BDMA_CHANNELS; ch++) {
        sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->bdma_irq[ch]);
    }
    s->spi = ssi_create_bus(DEVICE(obj), "spi");
}

static void ssd202d_flash_class_init(ObjectClass *klass, void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(klass), ssd202d_flash_reset);
}

static const TypeInfo ssd202d_flash_info = {
    .name = TYPE_SSD202D_FLASH,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SSD202DFlashState),
    .instance_init = ssd202d_flash_init,
    .class_init = ssd202d_flash_class_init,
};

/* The W25Q128 on the first -drive if=mtd, erased (all 0xff) without one. */
static void ssd202d_flash_create(void)
{
    DriveInfo *dinfo = drive_get(IF_MTD, 0, 0);
    DeviceState *dev = qdev_new(TYPE_SSD202D_FLASH);
    SSD202DFlashState *s = SSD202D_FLASH(dev);
    DeviceState *nor = qdev_new("w25q128");

    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, SSD202D_FSP_BASE);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, SSD202D_BDMA_BASE);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 2, SSD202D_ISP_BASE);
    for (unsigned ch = 0; ch < SSD202D_BDMA_CHANNELS; ch++) {
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), ch,
                           ssd202d_spi(ssd202d_bdma_spi[ch]));
    }
    if (dinfo) {
        qdev_prop_set_drive_err(nor, "drive", blk_by_legacy_dinfo(dinfo),
                                &error_fatal);
    }
    qdev_realize_and_unref(nor, BUS(s->spi), &error_fatal);
    s->cs = qdev_get_gpio_in_named(nor, SSI_GPIO_CS, 0);
    qemu_set_irq(s->cs, 1);
}

/* ---- SD controller (FCIE5) --------------------------------------------- */

/*
 * DMA addresses are MIU addresses (DRAM at 0x20000000). Insertion and
 * removal interrupts (main-intc 119) are not modelled; the card is there
 * from reset or not at all.
 */
#define SSD202D_SD_BASE         0x1F282000  /* bank 0x1410 */
#define SSD202D_SD_SPI          51
#define SSD202D_SD_CDZ_REG      0x1F001F1C  /* PM_GPIO (bank 0x000f) 0x47 */
#define   SD_CDZ_LEVEL          (1 << 2)

#define SD_MIE_EVENT    0x00
#define   SD_DATA_END           (1 << 0)
#define   SD_CMD_END            (1 << 1)
#define   SD_BUSY_END           (1 << 4)
#define SD_MIE_INT_EN   0x01
#define SD_DMA_ADDR     0x03    /* and 0x04 */
#define SD_DMA_LEN      0x05    /* and 0x06 */
#define SD_CMD_RSP_SIZE 0x0a    /* response bytes in [7:0] */
#define SD_CTL          0x0c
#define   SD_CTL_RSP_EN         (1 << 1)
#define   SD_CTL_CMD_EN         (1 << 2)
#define   SD_CTL_DTRX_EN        (1 << 3)
#define   SD_CTL_JOB_DIR        (1 << 4)    /* 1: write to the card */
#define   SD_CTL_ADMA_EN        (1 << 5)
#define   SD_CTL_JOB_START      (1 << 6)
#define   SD_CTL_BUSY_DET_ON    (1 << 8)
#define SD_STS          0x0d
#define   SD_STS_ERRORS         0x003f      /* write 1 to clear */
#define   SD_STS_CMD_NORSP      (1 << 3)
#define   SD_STS_DAT_RD_TOUT    (1 << 5)
#define   SD_STS_DAT_LINES      0x0f00      /* DAT0..3, high when idle */
#define SD_CFIFO        0x20    /* 0x20-0x27: command, then response bytes */
#define SD_FCIE_RST     0x3f
#define   SD_RST_SOFT           (1 << 0)    /* 0 holds the IP in reset */
#define   SD_RST_STS            0x000e      /* MIU, MIE, MCU: in reset */
#define SD_NREGS        0x80

/* ADMA descriptor: {end:1 miu:2 :13 job_cnt:16}, address, length, unused */
#define SD_ADMA_DESC    16
#define SD_ADMA_END     (1 << 0)

#define TYPE_SSD202D_SDMMC "ssd202d-sdmmc"
OBJECT_DECLARE_SIMPLE_TYPE(SSD202DSdmmcState, SSD202D_SDMMC)

struct SSD202DSdmmcState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    MemoryRegion cdz_io;
    SDBus sdbus;
    uint16_t regs[SD_NREGS];
    uint16_t cdz;           /* PM_GPIO 0x47 as written */
    qemu_irq irq;
};

static uint8_t ssd202d_sd_cfifo(SSD202DSdmmcState *s, unsigned i)
{
    return s->regs[SD_CFIFO + i / 2] >> (8 * (i & 1));
}

static void ssd202d_sd_set_cfifo(SSD202DSdmmcState *s, unsigned i, uint8_t v)
{
    unsigned sh = 8 * (i & 1);

    s->regs[SD_CFIFO + i / 2] =
        (s->regs[SD_CFIFO + i / 2] & ~(0xff << sh)) | (v << sh);
}

static void ssd202d_sd_update(SSD202DSdmmcState *s)
{
    qemu_set_irq(s->irq, !!(s->regs[SD_MIE_EVENT] & s->regs[SD_MIE_INT_EN]));
}

static uint32_t ssd202d_sd_reg32(SSD202DSdmmcState *s, unsigned reg)
{
    return s->regs[reg] | (uint32_t)s->regs[reg + 1] << 16;
}

static bool ssd202d_sd_transfer(SSD202DSdmmcState *s, bool write, uint32_t miu,
                                uint32_t len)
{
    uint8_t buf[512];

    for (uint32_t done = 0; done < len; ) {
        uint32_t n = MIN(len - done, sizeof(buf));
        hwaddr pa = SSD202D_RAM_BASE + miu + done;

        if (write) {
            address_space_read(&address_space_memory, pa,
                               MEMTXATTRS_UNSPECIFIED, buf, n);
            sdbus_write_data(&s->sdbus, buf, n);
        } else {
            if (!sdbus_data_ready(&s->sdbus)) {
                return false;
            }
            sdbus_read_data(&s->sdbus, buf, n);
            address_space_write(&address_space_memory, pa,
                                MEMTXATTRS_UNSPECIFIED, buf, n);
        }
        done += n;
    }
    return true;
}

static void ssd202d_sd_job(SSD202DSdmmcState *s)
{
    uint16_t ctl = s->regs[SD_CTL];
    bool write = ctl & SD_CTL_JOB_DIR;
    bool ok = true;

    if (ctl & SD_CTL_CMD_EN) {
        SDRequest req = {
            .cmd = ssd202d_sd_cfifo(s, 0) & 0x3f,
            .arg = ldl_be_p((uint8_t[4]){ ssd202d_sd_cfifo(s, 1),
                                          ssd202d_sd_cfifo(s, 2),
                                          ssd202d_sd_cfifo(s, 3),
                                          ssd202d_sd_cfifo(s, 4) }),
        };
        uint8_t rsp[16];
        unsigned want = s->regs[SD_CMD_RSP_SIZE] & 0xff;
        int got = sdbus_do_command(&s->sdbus, &req, rsp);

        if ((ctl & SD_CTL_RSP_EN) && got <= 0) {
            s->regs[SD_STS] |= SD_STS_CMD_NORSP;
            ok = false;
        } else if (ctl & SD_CTL_RSP_EN) {
            ssd202d_sd_set_cfifo(s, 0, want == 16 ? 0x3f : req.cmd);
            for (unsigned i = 1; i < want && i <= (unsigned)got; i++) {
                ssd202d_sd_set_cfifo(s, i, rsp[i - 1]);
            }
        }
        s->regs[SD_MIE_EVENT] |= SD_CMD_END;
    }
    if ((ctl & SD_CTL_DTRX_EN) && ok) {
        uint32_t addr = ssd202d_sd_reg32(s, SD_DMA_ADDR);

        if (ctl & SD_CTL_ADMA_EN) {
            for (unsigned i = 0; ok; i++) {
                uint32_t d[4];

                address_space_read(&address_space_memory,
                                   SSD202D_RAM_BASE + addr + i * SD_ADMA_DESC,
                                   MEMTXATTRS_UNSPECIFIED, d, sizeof(d));
                ok = ssd202d_sd_transfer(s, write, le32_to_cpu(d[1]),
                                         le32_to_cpu(d[2]));
                if (le32_to_cpu(d[0]) & SD_ADMA_END) {
                    break;
                }
            }
        } else {
            ok = ssd202d_sd_transfer(s, write, addr,
                                     ssd202d_sd_reg32(s, SD_DMA_LEN));
        }
        if (!ok) {
            s->regs[SD_STS] |= SD_STS_DAT_RD_TOUT;
        }
        s->regs[SD_MIE_EVENT] |= SD_DATA_END;
    }
}

static uint64_t ssd202d_sd_read(void *opaque, hwaddr addr, unsigned size)
{
    SSD202DSdmmcState *s = SSD202D_SDMMC(opaque);
    unsigned reg = addr >> 2;
    uint16_t regs[1] = { s->regs[reg] };

    switch (reg) {
    case SD_STS:
        regs[0] = (regs[0] & SD_STS_ERRORS) | SD_STS_DAT_LINES;
        break;
    case SD_FCIE_RST:
        regs[0] = (regs[0] & ~SD_RST_STS) |
                  ((regs[0] & SD_RST_SOFT) ? 0 : SD_RST_STS);
        break;
    }
    return ssd202d_reg16_read(regs, addr & 3, size);
}

static void ssd202d_sd_write(void *opaque, hwaddr addr, uint64_t value,
                             unsigned size)
{
    SSD202DSdmmcState *s = SSD202D_SDMMC(opaque);
    unsigned reg = addr >> 2;
    uint16_t old = s->regs[reg];
    uint16_t v = ssd202d_reg16_merge(old, addr, value, size);

    switch (reg) {
    case SD_MIE_EVENT:
        s->regs[reg] &= ~ssd202d_reg16_merge(0, addr, value, size);
        break;
    case SD_STS:
        s->regs[reg] &= ~(ssd202d_reg16_merge(0, addr, value, size) &
                          SD_STS_ERRORS);
        break;
    case SD_CTL:
        s->regs[reg] = v;
        if ((v & SD_CTL_BUSY_DET_ON) && !(old & SD_CTL_BUSY_DET_ON)) {
            s->regs[SD_MIE_EVENT] |= SD_BUSY_END;
        }
        if ((v & SD_CTL_JOB_START) && !(old & SD_CTL_JOB_START)) {
            ssd202d_sd_job(s);
            s->regs[reg] &= ~SD_CTL_JOB_START;
        }
        break;
    default:
        s->regs[reg] = v;
    }
    ssd202d_sd_update(s);
}

static const MemoryRegionOps ssd202d_sd_ops = {
    .read = ssd202d_sd_read,
    .write = ssd202d_sd_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static uint64_t ssd202d_sd_cdz_read(void *opaque, hwaddr addr, unsigned size)
{
    SSD202DSdmmcState *s = SSD202D_SDMMC(opaque);
    uint16_t v = s->cdz & ~SD_CDZ_LEVEL;

    if (!sdbus_get_inserted(&s->sdbus)) {
        v |= SD_CDZ_LEVEL;
    }
    return ssd202d_reg16_read(&v, addr, size);
}

static void ssd202d_sd_cdz_write(void *opaque, hwaddr addr, uint64_t value,
                                 unsigned size)
{
    SSD202DSdmmcState *s = SSD202D_SDMMC(opaque);

    s->cdz = ssd202d_reg16_merge(s->cdz, addr, value, size);
}

static const MemoryRegionOps ssd202d_sd_cdz_ops = {
    .read = ssd202d_sd_cdz_read,
    .write = ssd202d_sd_cdz_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void ssd202d_sd_reset(DeviceState *dev)
{
    SSD202DSdmmcState *s = SSD202D_SDMMC(dev);

    memset(s->regs, 0, sizeof(s->regs));
    s->regs[SD_FCIE_RST] = SD_RST_SOFT;
    s->cdz = 0;
    ssd202d_sd_update(s);
}

static void ssd202d_sd_init(Object *obj)
{
    SSD202DSdmmcState *s = SSD202D_SDMMC(obj);

    memory_region_init_io(&s->iomem, obj, &ssd202d_sd_ops, s,
                          "ssd202d.sdmmc", 4 * SD_NREGS);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    memory_region_init_io(&s->cdz_io, obj, &ssd202d_sd_cdz_ops, s,
                          "ssd202d.sd-cdz", 4);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->cdz_io);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    qbus_init(&s->sdbus, sizeof(s->sdbus), TYPE_SD_BUS, DEVICE(obj), "sd-bus");
}

static void ssd202d_sd_class_init(ObjectClass *klass, void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(klass), ssd202d_sd_reset);
}

static const TypeInfo ssd202d_sd_info = {
    .name = TYPE_SSD202D_SDMMC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SSD202DSdmmcState),
    .instance_init = ssd202d_sd_init,
    .class_init = ssd202d_sd_class_init,
};

/* The card on the first -drive if=sd; without one the slot is empty. */
static void ssd202d_sd_create(void)
{
    DriveInfo *dinfo = drive_get(IF_SD, 0, 0);
    DeviceState *dev = qdev_new(TYPE_SSD202D_SDMMC);

    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, SSD202D_SD_BASE);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, SSD202D_SD_CDZ_REG);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, ssd202d_spi(SSD202D_SD_SPI));
    if (dinfo) {
        DeviceState *card = qdev_new(TYPE_SD_CARD);

        qdev_prop_set_drive_err(card, "drive", blk_by_legacy_dinfo(dinfo),
                                &error_fatal);
        qdev_realize_and_unref(card, qdev_get_child_bus(dev, "sd-bus"),
                               &error_fatal);
    }
}

/* ---- I2C masters (MIIC) ------------------------------------------------ */

/*
 * The vendor driver sets command bits read-modify-write, so any write
 * carrying one runs it and the bit reads back clear. Mainline's i2c-msc313e
 * waits for the interrupt instead and reads which command finished from
 * STATE's event bits, replaced at each command.
 */
#define SSD202D_I2C0_BASE       0x1F223000
#define SSD202D_I2C1_BASE       0x1F223200
#define SSD202D_I2C0_SPI        68
#define SSD202D_I2C1_SPI        69

#define MIIC_CFG        0x00
#define   MIIC_CFG_RESET        (1 << 0)
#define   MIIC_CFG_ENINT        (1 << 2)
#define MIIC_CMD        0x01    /* START [0], STOP [8] */
#define   MIIC_START            (1 << 0)
#define   MIIC_STOP             (1 << 8)
#define MIIC_WDATA      0x02    /* byte to send [7:0], NACK [8] */
#define   MIIC_NACK             (1 << 8)
#define MIIC_RDATA      0x03    /* byte received [7:0]; trigger [8], last [9] */
#define   MIIC_RD_TRIG          (1 << 8)
#define   MIIC_RD_LAST          (1 << 9)
#define MIIC_INT        0x04
#define   MIIC_INT_DONE         (1 << 0)
#define MIIC_STATE      0x05    /* [4:0]: 0 idle; [13:8]: the last event */
#define   MIIC_EV_START         (1 << 8)
#define   MIIC_EV_STOP          (1 << 9)
#define   MIIC_EV_RX            (1 << 10)
#define   MIIC_EV_TX            (1 << 11)
#define   MIIC_EV_MASK          0x3f00
#define MIIC_NREGS      0x80

#define TYPE_SSD202D_I2C "ssd202d-i2c"
OBJECT_DECLARE_SIMPLE_TYPE(SSD202DI2CState, SSD202D_I2C)

struct SSD202DI2CState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    I2CBus *bus;
    char *bus_name;
    uint16_t regs[MIIC_NREGS];
    qemu_irq irq;
    bool started;       /* START sent, address not yet */
    bool active;        /* addressed a device that ACKed */
    bool recv;
};

static void ssd202d_i2c_stop(SSD202DI2CState *s)
{
    if (s->active) {
        i2c_end_transfer(s->bus);
    }
    s->started = s->active = false;
    s->regs[MIIC_STATE] = 0;
}

static void ssd202d_i2c_done(SSD202DI2CState *s, uint16_t event)
{
    s->regs[MIIC_INT] |= MIIC_INT_DONE;
    s->regs[MIIC_STATE] = (s->regs[MIIC_STATE] & ~MIIC_EV_MASK) | event;
}

static uint64_t ssd202d_i2c_read(void *opaque, hwaddr addr, unsigned size)
{
    return ssd202d_reg16_read(SSD202D_I2C(opaque)->regs, addr, size);
}

static void ssd202d_i2c_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned size)
{
    SSD202DI2CState *s = SSD202D_I2C(opaque);
    unsigned reg = addr >> 2;
    uint16_t written = ssd202d_reg16_merge(0, addr, value, size);
    uint16_t v = ssd202d_reg16_merge(s->regs[reg], addr, value, size);

    switch (reg) {
    case MIIC_CFG:
        s->regs[reg] = v;
        if (v & MIIC_CFG_RESET) {
            ssd202d_i2c_stop(s);
        }
        break;
    case MIIC_CMD:
        if (written & MIIC_START) {
            s->started = true;      /* a repeated START too */
            s->regs[MIIC_STATE] = 1;
            ssd202d_i2c_done(s, MIIC_EV_START);
        }
        if (written & MIIC_STOP) {
            ssd202d_i2c_stop(s);
            ssd202d_i2c_done(s, MIIC_EV_STOP);
        }
        break;
    case MIIC_WDATA:
        if (addr & 1) {
            break;      /* NACK status, read-only */
        }
        s->regs[reg] = (s->regs[reg] & ~0xff) | (written & 0xff);
        if (s->started) {
            bool nack;

            if (s->active) {
                i2c_end_transfer(s->bus);
            }
            s->recv = written & 1;
            nack = i2c_start_transfer(s->bus, (written & 0xff) >> 1, s->recv);
            s->active = !nack;
            s->started = false;
            s->regs[reg] = nack ? s->regs[reg] | MIIC_NACK
                                : s->regs[reg] & ~MIIC_NACK;
        } else if (s->active && !s->recv) {
            s->regs[reg] = i2c_send(s->bus, written & 0xff)
                           ? s->regs[reg] | MIIC_NACK
                           : s->regs[reg] & ~MIIC_NACK;
        } else {
            s->regs[reg] |= MIIC_NACK;
        }
        ssd202d_i2c_done(s, MIIC_EV_TX);
        break;
    case MIIC_RDATA:
        if (written & MIIC_RD_TRIG) {
            uint8_t b = 0xff;

            if (s->active && s->recv) {
                b = i2c_recv(s->bus);
                if (written & MIIC_RD_LAST) {
                    i2c_nack(s->bus);
                }
            }
            s->regs[reg] = b;
            ssd202d_i2c_done(s, MIIC_EV_RX);
        }
        break;
    case MIIC_INT:
        s->regs[reg] &= ~(written & MIIC_INT_DONE);
        break;
    case MIIC_STATE:
        break;
    default:
        s->regs[reg] = v;
    }
    qemu_set_irq(s->irq, (s->regs[MIIC_INT] & MIIC_INT_DONE) &&
                         (s->regs[MIIC_CFG] & MIIC_CFG_ENINT));
}

static const MemoryRegionOps ssd202d_i2c_ops = {
    .read = ssd202d_i2c_read,
    .write = ssd202d_i2c_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void ssd202d_i2c_reset(DeviceState *dev)
{
    SSD202DI2CState *s = SSD202D_I2C(dev);

    ssd202d_i2c_stop(s);
    memset(s->regs, 0, sizeof(s->regs));
}

static void ssd202d_i2c_realize(DeviceState *dev, Error **errp)
{
    SSD202DI2CState *s = SSD202D_I2C(dev);

    memory_region_init_io(&s->iomem, OBJECT(dev), &ssd202d_i2c_ops, s,
                          s->bus_name, 4 * MIIC_NREGS);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);
    s->bus = i2c_init_bus(dev, s->bus_name);
}

static Property ssd202d_i2c_properties[] = {
    DEFINE_PROP_STRING("bus-name", SSD202DI2CState, bus_name),
    DEFINE_PROP_END_OF_LIST(),
};

static void ssd202d_i2c_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = ssd202d_i2c_realize;
    device_class_set_props(dc, ssd202d_i2c_properties);
    device_class_set_legacy_reset(dc, ssd202d_i2c_reset);
}

static const TypeInfo ssd202d_i2c_info = {
    .name = TYPE_SSD202D_I2C,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(SSD202DI2CState),
    .class_init = ssd202d_i2c_class_init,
};

static I2CBus *ssd202d_i2c_create(hwaddr base, unsigned spi, const char *name)
{
    DeviceState *dev = qdev_new(TYPE_SSD202D_I2C);

    qdev_prop_set_string(dev, "bus-name", name);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, base);
    sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, ssd202d_spi(spi));
    return SSD202D_I2C(dev)->bus;
}

/* ---- USB PHY calibration ------------------------------------------------- */

/*
 * The UTMI PHYs' calibration, which ehci-mstar.c polls with no timeout; the
 * results are the unit's (riu_r 0x1421/0x1425 0x1e: 0x75F2, 0x71D2). The
 * EHCI controllers are the catch-all's: their reset times out and
 * ehci-hcd's probe fails, leaving USB absent.
 */
#define UTMI_CA_START   (1 << 0)
#define UTMI_CA_END     (1 << 1)

#define UTMI_CA_RESULT  0xfff0

typedef struct SSD202DUtmiCa {
    hwaddr addr;
    uint16_t result;
    uint16_t reg;
} SSD202DUtmiCa;

static SSD202DUtmiCa ssd202d_utmi_ca[] = {
    { 0x1F284278, 0x75f0 },     /* UTMI0 */
    { 0x1F284A78, 0x71d0 },     /* UTMI1 */
};

static uint64_t ssd202d_utmi_read(void *opaque, hwaddr addr, unsigned size)
{
    return ssd202d_reg16_read(&((SSD202DUtmiCa *)opaque)->reg, addr, size);
}

static void ssd202d_utmi_write(void *opaque, hwaddr addr, uint64_t value,
                               unsigned size)
{
    SSD202DUtmiCa *ca = opaque;
    uint16_t v = ssd202d_reg16_merge(ca->reg, addr, value, size);

    if (v & UTMI_CA_START) {
        v &= ~UTMI_CA_END;
    } else if (ca->reg & UTMI_CA_START) {
        v = (v & ~UTMI_CA_RESULT) | ca->result | UTMI_CA_END;
    }
    ca->reg = v;
}

static const MemoryRegionOps ssd202d_utmi_ops = {
    .read = ssd202d_utmi_read,
    .write = ssd202d_utmi_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void ssd202d_utmi_create(MemoryRegion *sysmem)
{
    for (unsigned i = 0; i < ARRAY_SIZE(ssd202d_utmi_ca); i++) {
        MemoryRegion *mr = g_new(MemoryRegion, 1);

        memory_region_init_io(mr, NULL, &ssd202d_utmi_ops, &ssd202d_utmi_ca[i],
                              "ssd202d.utmi-ca", 4);
        memory_region_add_subregion(sysmem, ssd202d_utmi_ca[i].addr, mr);
    }
}

/* ---- start/finish handshakes ------------------------------------------- */

/*
 * Blocks whose work QEMU completes at once:
 *
 * - MIU write-pipe flush, mstar_chip_flush_miu_pipe() (mach-sstar/
 *   infinity2m/soc.c): bank 0x1022 register 0x05 bit 0, finished in
 *   register 0x10 bit 12.
 * - CPU PLL frequency glide (LPF), ms_cpuclk_set_rate() (clk/infinity2m/
 *   ms_complex_clk.c): bank 0x1032 register 0x54 bit 0, finished in
 *   register 0x5d bit 0.
 */
typedef struct SSD202DHandshake {
    const char *name;
    hwaddr start_addr;
    uint16_t start_bit;
    hwaddr done_addr;
    uint16_t done_bit;
    MemoryRegion start_io;
    MemoryRegion done_io;
    uint16_t start;
    uint16_t done;
} SSD202DHandshake;

static SSD202DHandshake ssd202d_handshakes[] = {
    { "miu-flush", 0x1F204414, 1 << 0, 0x1F204440, 1 << 12 },
    { "cpupll-lpf", 0x1F206550, 1 << 0, 0x1F206574, 1 << 0 },
};

static uint64_t ssd202d_hs_start_read(void *opaque, hwaddr addr, unsigned size)
{
    return ssd202d_reg16_read(&((SSD202DHandshake *)opaque)->start, addr, size);
}

static void ssd202d_hs_start_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned size)
{
    SSD202DHandshake *h = opaque;
    uint16_t v = ssd202d_reg16_merge(h->start, addr, value, size);

    if (!(v & h->start_bit)) {
        h->done &= ~h->done_bit;
    } else if (!(h->start & h->start_bit)) {
        h->done |= h->done_bit;
    }
    h->start = v;
}

static uint64_t ssd202d_hs_done_read(void *opaque, hwaddr addr, unsigned size)
{
    return ssd202d_reg16_read(&((SSD202DHandshake *)opaque)->done, addr, size);
}

static void ssd202d_hs_done_write(void *opaque, hwaddr addr, uint64_t value,
                                  unsigned size)
{
    SSD202DHandshake *h = opaque;
    uint16_t v = ssd202d_reg16_merge(h->done, addr, value, size);

    h->done = (v & ~h->done_bit) | (h->done & h->done_bit);
}

static const MemoryRegionOps ssd202d_hs_start_ops = {
    .read = ssd202d_hs_start_read,
    .write = ssd202d_hs_start_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static const MemoryRegionOps ssd202d_hs_done_ops = {
    .read = ssd202d_hs_done_read,
    .write = ssd202d_hs_done_write,
    .impl.min_access_size = 1,
    .impl.max_access_size = 2,
    .valid.min_access_size = 1,
    .valid.max_access_size = 4,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void ssd202d_handshakes_create(MemoryRegion *sysmem)
{
    for (unsigned i = 0; i < ARRAY_SIZE(ssd202d_handshakes); i++) {
        SSD202DHandshake *h = &ssd202d_handshakes[i];
        g_autofree char *start = g_strdup_printf("ssd202d.%s-start", h->name);
        g_autofree char *done = g_strdup_printf("ssd202d.%s-done", h->name);

        memory_region_init_io(&h->start_io, NULL, &ssd202d_hs_start_ops, h,
                              start, 4);
        memory_region_add_subregion(sysmem, h->start_addr, &h->start_io);
        memory_region_init_io(&h->done_io, NULL, &ssd202d_hs_done_ops, h,
                              done, 4);
        memory_region_add_subregion(sysmem, h->done_addr, &h->done_io);
    }
}

/* ---- boot ROM: secondary CPU release ------------------------------------ */

/*
 * The ROM itself is not available; this follows the kernel's protocol, not
 * its code.
 */
static const ARMInsnFixup ssd202d_smpboot[] = {
    { 0xe59f2038 },             /* ldr   r2, gic_cpu_if */
    { 0xe59f0038 },             /* ldr   r0, second_base */
    { 0xe3a01001 },             /* mov   r1, #1 */
    { 0xe5821000 },             /* str   r1, [r2]        GICC_CTLR.Enable */
    { 0xe3a010ff },             /* mov   r1, #0xff */
    { 0xe5821004 },             /* str   r1, [r2, #4]    GICC_PMR */
    { 0, FIXUP_DSB },           /* dsb */
    { 0xe320f003 },             /* 1: wfi */
    { 0xe1d015b8 },             /* ldrh  r1, [r0, #0x58] magic */
    { 0xe30b3abe },             /* movw  r3, #0xbabe */
    { 0xe1510003 },             /* cmp   r1, r3 */
    { 0x1afffffa },             /* bne   1b */
    { 0xe1d015b0 },             /* ldrh  r1, [r0, #0x50] entry, low half */
    { 0xe1d034bc },             /* ldrh  r3, [r0, #0x4c] entry, high half */
    { 0xe1811803 },             /* orr   r1, r1, r3, lsl #16 */
    { 0xe12fff11 },             /* bx    r1 */
    { 0, FIXUP_GIC_CPU_IF },    /* gic_cpu_if: .word */
    { 0, FIXUP_BOOTREG },       /* second_base: .word */
    { 0, FIXUP_TERMINATOR }
};

static void ssd202d_write_secondary(ARMCPU *cpu,
                                    const struct arm_boot_info *info)
{
    uint32_t fixupcontext[FIXUP_MAX] = {
        [FIXUP_GIC_CPU_IF] = info->gic_cpu_if_addr,
        [FIXUP_BOOTREG] = info->smp_bootreg_addr,
        [FIXUP_DSB] = 0xf57ff04f,   /* dsb sy */
    };

    arm_write_bootloader("ssd202d.smpboot", arm_boot_address_space(cpu, info),
                         info->smp_loader_start, ssd202d_smpboot, fixupcontext);
}

static void ssd202d_reset_secondary(ARMCPU *cpu,
                                    const struct arm_boot_info *info)
{
    cpu_set_pc(CPU(cpu), info->smp_loader_start);
}

/* ---- machine ------------------------------------------------------------ */

static struct arm_boot_info ssd202d_binfo;

static void ssd202d_init(MachineState *ms)
{
    MemoryRegion *sysmem = get_system_memory();
    MemoryRegion *bootrom = g_new(MemoryRegion, 1);
    DeviceState *dev;
    SysBusDevice *busdev;
    unsigned n, ncpu = ms->smp.cpus;

    for (n = 0; n < ncpu; n++) {
        Object *cpu = object_new(ms->cpu_type);

        object_property_set_int(cpu, "reset-cbar", SSD202D_GIC_BASE,
                                &error_abort);
        object_property_set_uint(cpu, "cntfrq", SSD202D_CNTFRQ, &error_abort);
        qdev_realize(DEVICE(cpu), NULL, &error_fatal);
    }

    /* After the CPUs: it wires itself to their generic timer outputs. */
    dev = qdev_new(TYPE_A15MPCORE_PRIV);
    qdev_prop_set_uint32(dev, "num-cpu", ncpu);
    qdev_prop_set_uint32(dev, "num-irq", SSD202D_NUM_IRQ);
    busdev = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(busdev, &error_fatal);
    ssd202d_gic = dev;
    sysbus_mmio_map(busdev, 0, SSD202D_GIC_BASE);
    for (n = 0; n < ncpu; n++) {
        DeviceState *cpudev = DEVICE(qemu_get_cpu(n));

        sysbus_connect_irq(busdev, n, qdev_get_gpio_in(cpudev, ARM_CPU_IRQ));
        sysbus_connect_irq(busdev, n + ncpu,
                           qdev_get_gpio_in(cpudev, ARM_CPU_FIQ));
        sysbus_connect_irq(busdev, n + 2 * ncpu,
                           qdev_get_gpio_in(cpudev, ARM_CPU_VIRQ));
        sysbus_connect_irq(busdev, n + 3 * ncpu,
                           qdev_get_gpio_in(cpudev, ARM_CPU_VFIQ));
    }

    memory_region_add_subregion(sysmem, SSD202D_RAM_BASE, ms->ram);
    memory_region_init_rom(bootrom, NULL, "ssd202d.bootrom",
                           SSD202D_BOOTROM_SIZE, &error_fatal);
    memory_region_add_subregion(sysmem, SSD202D_BOOTROM_BASE, bootrom);

    dev = qdev_new(TYPE_SSD202D_UNIMP);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    memory_region_add_subregion_overlap(sysmem, 0,
        sysbus_mmio_get_region(SYS_BUS_DEVICE(dev), 0), -1000);

    ssd202d_intc_create();
    ssd202d_uart_init(sysmem, SSD202D_UART0_BASE, ssd202d_spi(SSD202D_UART0_SPI),
                      serial_hd(0));
    ssd202d_flash_create();
    ssd202d_sd_create();
    ssd202d_i2c_create(SSD202D_I2C0_BASE, SSD202D_I2C0_SPI, "i2c0");
    i2c_slave_create_simple(ssd202d_i2c_create(SSD202D_I2C1_BASE, SSD202D_I2C1_SPI, "i2c1"),
                            "ssd202d-axp223", 0x34);
    ssd202d_handshakes_create(sysmem);
    ssd202d_utmi_create(sysmem);

    /*
     * The kernel runs in Secure SVC as under Miyoo's U-Boot (its GIC code
     * writes GICD_IGROUPR), with ATAGs in r2 that it merges into the DTB
     * built into the Image.
     */
    ssd202d_binfo = (struct arm_boot_info) {
        .ram_size = ms->ram_size,
        .loader_start = SSD202D_RAM_BASE,
        .board_id = -1,
        .secure_boot = true,
        .smp_loader_start = SSD202D_BOOTROM_BASE,
        .smp_bootreg_addr = SSD202D_SECOND_BASE,
        .gic_cpu_if_addr = SSD202D_GIC_CPU_IF,
        .write_secondary_boot = ssd202d_write_secondary,
        .secondary_cpu_reset_hook = ssd202d_reset_secondary,
    };
    if (!qtest_enabled()) {
        arm_load_kernel(ARM_CPU(first_cpu), ms, &ssd202d_binfo);
    }
}

static void ssd202d_machine_init(MachineClass *mc)
{
    mc->desc = "SigmaStar SSD202D, Miyoo Mini Plus (Cortex-A7)";
    mc->init = ssd202d_init;
    mc->min_cpus = 1;
    mc->max_cpus = 2;
    mc->default_cpus = 2;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a7");
    mc->default_ram_size = 128 * MiB;
    mc->default_ram_id = "ssd202d.ram";
}

DEFINE_MACHINE("ssd202d", ssd202d_machine_init)

static void ssd202d_register_types(void)
{
    type_register_static(&ssd202d_unimp_info);
    type_register_static(&ssd202d_flash_info);
    type_register_static(&ssd202d_intc_info);
    type_register_static(&ssd202d_sd_info);
    type_register_static(&ssd202d_i2c_info);
}

type_init(ssd202d_register_types)
