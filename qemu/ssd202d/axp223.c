/*
 * The Miyoo Mini Plus's X-Powers AXP223 PMIC, at I2C1 0x34.
 *
 * Reset values come from "regs", the table Onion's `axp` tool prints with no
 * arguments. Without it, only the IC type is set, to what Miyoo's tool checks
 * for (bits 1-2 nonzero).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "hw/i2c/i2c.h"
#include "hw/qdev-properties.h"
#include "sysemu/runstate.h"
#include "qom/object.h"

#define TYPE_SSD202D_AXP223 "ssd202d-axp223"
OBJECT_DECLARE_SIMPLE_TYPE(SSD202DAxpState, SSD202D_AXP223)

#define AXP_POWER_STATUS    0x00
#define AXP_CHARGE_STATUS   0x01
#define AXP_IC_TYPE         0x03
#define AXP_OFF_CTRL        0x32
#define   AXP_OFF               (1 << 7)
#define AXP_IRQ_STATUS1     0x48
#define AXP_IRQ_STATUS6     0x4d

struct SSD202DAxpState {
    I2CSlave parent_obj;
    char *regs_file;
    uint8_t reset[256];
    uint8_t regs[256];
    uint8_t ptr;
    bool have_ptr;
};

static void axp_write_reg(SSD202DAxpState *s, uint8_t reg, uint8_t v)
{
    switch (reg) {
    case AXP_POWER_STATUS:
    case AXP_CHARGE_STATUS:
    case AXP_IC_TYPE:
        break;
    case AXP_IRQ_STATUS1 ... AXP_IRQ_STATUS6:
        s->regs[reg] &= ~v;
        break;
    case AXP_OFF_CTRL:
        s->regs[reg] = v & ~AXP_OFF;
        if (v & AXP_OFF) {
            qemu_log("ssd202d axp223: power off\n");
            qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN);
        }
        break;
    default:
        s->regs[reg] = v;
    }
}

static int axp_event(I2CSlave *i2c, enum i2c_event event)
{
    SSD202DAxpState *s = SSD202D_AXP223(i2c);

    if (event == I2C_START_SEND) {
        s->have_ptr = false;
    }
    return 0;
}

static int axp_send(I2CSlave *i2c, uint8_t data)
{
    SSD202DAxpState *s = SSD202D_AXP223(i2c);

    if (!s->have_ptr) {
        s->ptr = data;
        s->have_ptr = true;
    } else {
        axp_write_reg(s, s->ptr++, data);
    }
    return 0;
}

static uint8_t axp_recv(I2CSlave *i2c)
{
    SSD202DAxpState *s = SSD202D_AXP223(i2c);

    return s->regs[s->ptr++];
}

static void axp_reset(DeviceState *dev)
{
    SSD202DAxpState *s = SSD202D_AXP223(dev);

    memcpy(s->regs, s->reset, sizeof(s->regs));
    s->ptr = 0;
    s->have_ptr = false;
}

static void axp_realize(DeviceState *dev, Error **errp)
{
    SSD202DAxpState *s = SSD202D_AXP223(dev);
    g_autofree char *text = NULL;
    g_auto(GStrv) lines = NULL;
    GError *err = NULL;

    s->reset[AXP_IC_TYPE] = 0x06;
    if (!s->regs_file) {
        return;
    }
    if (!g_file_get_contents(s->regs_file, &text, NULL, &err)) {
        error_setg(errp, "regs: %s", err->message);
        g_error_free(err);
        return;
    }
    lines = g_strsplit(text, "\n", -1);
    for (unsigned i = 0; lines[i]; i++) {
        g_auto(GStrv) f = g_strsplit_set(g_strstrip(lines[i]), " :", -1);
        unsigned base, n = 0;
        char *end;

        if (!f[0] || !g_ascii_isxdigit(f[0][0])) {
            continue;       /* the usage text above the table */
        }
        base = strtoul(f[0], &end, 16);
        if (*end || base > 0xf0 || base & 0xf) {
            error_setg(errp, "regs: %s:%u: not an `axp` table row",
                       s->regs_file, i + 1);
            return;
        }
        for (unsigned j = 1; f[j]; j++) {
            if (!*f[j]) {
                continue;   /* the empty field between " :" */
            }
            if (n == 16) {
                error_setg(errp, "regs: %s:%u: more than 16 values",
                           s->regs_file, i + 1);
                return;
            }
            if (strcmp(f[j], "--")) {
                s->reset[base + n] = strtoul(f[j], NULL, 16);
            }
            n++;
        }
    }
}

static Property axp_properties[] = {
    DEFINE_PROP_STRING("regs", SSD202DAxpState, regs_file),
    DEFINE_PROP_END_OF_LIST(),
};

static void axp_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    I2CSlaveClass *sc = I2C_SLAVE_CLASS(klass);

    dc->realize = axp_realize;
    device_class_set_props(dc, axp_properties);
    device_class_set_legacy_reset(dc, axp_reset);
    sc->event = axp_event;
    sc->send = axp_send;
    sc->recv = axp_recv;
}

static const TypeInfo axp_info = {
    .name = TYPE_SSD202D_AXP223,
    .parent = TYPE_I2C_SLAVE,
    .instance_size = sizeof(SSD202DAxpState),
    .class_init = axp_class_init,
};

static void axp_register_types(void)
{
    type_register_static(&axp_info);
}

type_init(axp_register_types)
