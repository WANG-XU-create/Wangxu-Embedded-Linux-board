/*
 * Quard-Star I2C master controller
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Register model:
 *   0x00 CTRL   : bit0 START, bit1 STOP, bit2 READ
 *   0x04 STATUS : bit0 BUSY, bit1 NAK
 *   0x08 ADDR   : 7-bit slave address
 *   0x0c DATA   : send/receive one byte
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/module.h"
#include "hw/sysbus.h"
#include "hw/i2c/i2c.h"
#include "qom/object.h"

#define TYPE_QUARD_I2C "quard-i2c"
OBJECT_DECLARE_SIMPLE_TYPE(QuardI2CState, QUARD_I2C)

#define QUARD_I2C_CTRL          0x00
#define QUARD_I2C_STATUS        0x04
#define QUARD_I2C_ADDR          0x08
#define QUARD_I2C_DATA          0x0c

#define QUARD_I2C_CTRL_START    BIT(0)
#define QUARD_I2C_CTRL_STOP     BIT(1)
#define QUARD_I2C_CTRL_READ     BIT(2)

#define QUARD_I2C_STATUS_BUSY   BIT(0)
#define QUARD_I2C_STATUS_NAK    BIT(1)

struct QuardI2CState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    I2CBus *bus;

    uint32_t ctrl;
    uint32_t status;
    uint32_t addr;
    uint32_t data;
};

static void quard_i2c_reset(DeviceState *dev)
{
    QuardI2CState *s = QUARD_I2C(dev);

    s->ctrl = 0;
    s->status = 0;
    s->addr = 0;
    s->data = 0;
}

static uint64_t quard_i2c_read(void *opaque, hwaddr offset, unsigned size)
{
    QuardI2CState *s = opaque;

    switch (offset) {
    case QUARD_I2C_CTRL:
        return s->ctrl;
    case QUARD_I2C_STATUS:
        return s->status;
    case QUARD_I2C_ADDR:
        return s->addr;
    case QUARD_I2C_DATA:
        if (s->status & QUARD_I2C_STATUS_BUSY) {
            s->data = i2c_recv(s->bus);
        }
        return s->data;
    default:
        return 0;
    }
}

static void quard_i2c_write(void *opaque, hwaddr offset,
                            uint64_t value, unsigned size)
{
    QuardI2CState *s = opaque;

    switch (offset) {
    case QUARD_I2C_CTRL:
        s->ctrl = value;
        if (value & QUARD_I2C_CTRL_START) {
            int ret = i2c_start_transfer(s->bus, s->addr & 0x7f,
                                         !!(value & QUARD_I2C_CTRL_READ));
            if (ret) {
                s->status |= QUARD_I2C_STATUS_NAK;
                s->status &= ~QUARD_I2C_STATUS_BUSY;
            } else {
                s->status &= ~QUARD_I2C_STATUS_NAK;
                s->status |= QUARD_I2C_STATUS_BUSY;
            }
        }
        if (value & QUARD_I2C_CTRL_STOP) {
            i2c_end_transfer(s->bus);
            s->status &= ~QUARD_I2C_STATUS_BUSY;
        }
        break;
    case QUARD_I2C_ADDR:
        s->addr = value & 0x7f;
        break;
    case QUARD_I2C_DATA:
        s->data = value & 0xff;
        if (s->status & QUARD_I2C_STATUS_BUSY) {
            if (i2c_send(s->bus, s->data)) {
                s->status |= QUARD_I2C_STATUS_NAK;
            }
        }
        break;
    default:
        break;
    }
}

static const MemoryRegionOps quard_i2c_ops = {
    .read = quard_i2c_read,
    .write = quard_i2c_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void quard_i2c_realize(DeviceState *dev, Error **errp)
{
    QuardI2CState *s = QUARD_I2C(dev);

    memory_region_init_io(&s->iomem, OBJECT(s), &quard_i2c_ops, s,
                          "quard-i2c", 0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->iomem);

    s->bus = i2c_init_bus(dev, "i2c");
}

static void quard_i2c_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = quard_i2c_realize;
    dc->reset = quard_i2c_reset;
}

static const TypeInfo quard_i2c_info = {
    .name = TYPE_QUARD_I2C,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(QuardI2CState),
    .class_init = quard_i2c_class_init,
};

static void quard_i2c_register_types(void)
{
    type_register_static(&quard_i2c_info);
}

type_init(quard_i2c_register_types)
