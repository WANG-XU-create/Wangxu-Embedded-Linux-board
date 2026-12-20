/*
 * QEMU RISC-V Quard-Star Board
 *
 * Copyright (c) 2024 Quard
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2 or later, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "qemu/osdep.h"
#include "qemu/units.h"
#include "qemu/error-report.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "hw/boards.h"
#include "hw/loader.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/char/serial.h"
#include "hw/intc/riscv_aclint.h"
#include "hw/intc/sifive_plic.h"
#include "hw/block/flash.h"
#include "hw/qdev-properties.h"
#include "target/riscv/cpu.h"
#include "hw/riscv/riscv_hart.h"
#include "hw/riscv/boot.h"
#include "hw/riscv/quard_star.h"
#include "sysemu/sysemu.h"
#include "hw/i2c/i2c.h"
#include "hw/nvram/eeprom_at24c.h"

enum {
    QUARD_STAR_DEBUG,
    QUARD_STAR_MROM,
    QUARD_STAR_UART0,
    QUARD_STAR_UART1,
    QUARD_STAR_UART2,
    QUARD_STAR_SCRATCH,
    QUARD_STAR_CLINT,
    QUARD_STAR_PLIC,
    QUARD_STAR_FLASH,
    QUARD_STAR_DRAM,
    QUARD_STAR_GPIO,
};

enum {
    QUARD_STAR_UART0_IRQ = 10,
    QUARD_STAR_UART1_IRQ = 11,
    QUARD_STAR_UART2_IRQ = 12,
    QUARD_STAR_PLIC_NUM_SOURCES = 64,
    QUARD_STAR_PLIC_NUM_PRIORITIES = 7,
    QUARD_STAR_PLIC_PRIORITY_BASE = 0x00,
    QUARD_STAR_PLIC_PENDING_BASE = 0x1000,
    QUARD_STAR_PLIC_ENABLE_BASE = 0x2000,
    QUARD_STAR_PLIC_ENABLE_STRIDE = 0x80,
    QUARD_STAR_PLIC_CONTEXT_BASE = 0x200000,
    QUARD_STAR_PLIC_CONTEXT_STRIDE = 0x1000,
};

#define QUARD_STAR_SCRATCH_IRQ  13

#define QUARD_SCRATCH_VERSION      0x00
#define QUARD_SCRATCH_REG          0x04
#define QUARD_SCRATCH_IRQ_STATUS   0x08
#define QUARD_SCRATCH_IRQ_ENABLE   0x0c
#define QUARD_SCRATCH_IRQ_TRIGGER  0x10
#define QUARD_SCRATCH_TIMER_PERIOD  0x14
#define QUARD_SCRATCH_TIMER_ENABLE  0x18
#define QUARD_SCRATCH_TIMER_COUNT   0x1c
#define QUARD_GPIO_DIR 0x00
#define QUARD_GPIO_OUT 0x04
#define QUARD_GPIO_IN  0x08

#define QUARD_STAR_FLASH_SIZE   (32 * MiB)
#define QUARD_STAR_FLASH_SECTOR_SIZE (256 * KiB)

static const MemMapEntry quard_star_memmap[] = {
    [QUARD_STAR_DEBUG]  = {        0x0,      0x100 },
    [QUARD_STAR_MROM]   = {     0x1000,     0xf000 },
    [QUARD_STAR_UART0]  = { 0x10000000,      0x100 },
    [QUARD_STAR_UART1]  = { 0x10001000,      0x100 },
    [QUARD_STAR_UART2]  = { 0x10002000,      0x100 },
    [QUARD_STAR_SCRATCH] = { 0x10003000, 0x1000 },
    [QUARD_STAR_GPIO] = { 0x10005000, 0x1000 },
    [QUARD_STAR_CLINT]  = {  0x2000000,    0x10000 },
    [QUARD_STAR_PLIC]   = {  0xc000000,  0x4000000 },
    [QUARD_STAR_FLASH]  = { 0x20000000, QUARD_STAR_FLASH_SIZE },
    [QUARD_STAR_DRAM]   = { 0x80000000,        0x0 },
};

struct QuardStarState {
    MachineState parent;
    RISCVHartArrayState hart_array;
    PFlashCFI01 *flash;
    MemoryRegion scratch_mem;
    uint32_t scratch_reg;
    uint32_t scratch_irq_status;
    uint32_t scratch_irq_enable;
    qemu_irq scratch_irq;

    QEMUTimer *scratch_timer;
    uint32_t scratch_timer_period_us;
    uint32_t scratch_timer_enabled;
    uint32_t scratch_timer_count;

    MemoryRegion gpio_mem;
    uint32_t gpio_dir;
    uint32_t gpio_out;
    uint32_t gpio_in;
};

#define TYPE_QUARD_STAR_MACHINE MACHINE_TYPE_NAME("quard-star")
OBJECT_DECLARE_SIMPLE_TYPE(QuardStarState, QUARD_STAR_MACHINE)

static void quard_star_flash_create(QuardStarState *s)
{
    DeviceState *dev = qdev_new(TYPE_PFLASH_CFI01);

    qdev_prop_set_uint64(dev, "sector-length", QUARD_STAR_FLASH_SECTOR_SIZE);
    qdev_prop_set_uint8(dev, "width", 4);
    qdev_prop_set_uint8(dev, "device-width", 2);
    qdev_prop_set_bit(dev, "big-endian", false);
    qdev_prop_set_uint16(dev, "id0", 0x89);
    qdev_prop_set_uint16(dev, "id1", 0x18);
    qdev_prop_set_uint16(dev, "id2", 0x00);
    qdev_prop_set_uint16(dev, "id3", 0x00);
    qdev_prop_set_string(dev, "name", "quard_star.flash");

    object_property_add_child(OBJECT(s), "quard_star.flash", OBJECT(dev));
    object_property_add_alias(OBJECT(s), "pflash0",
                              OBJECT(dev), "drive");

    s->flash = PFLASH_CFI01(dev);
}

static void quard_star_flash_map(QuardStarState *s, MemoryRegion *sysmem)
{
    PFlashCFI01 *flash = s->flash;
    DeviceState *dev = DEVICE(flash);
    hwaddr base = quard_star_memmap[QUARD_STAR_FLASH].base;
    hwaddr size = quard_star_memmap[QUARD_STAR_FLASH].size;

    assert(QEMU_IS_ALIGNED(size, QUARD_STAR_FLASH_SECTOR_SIZE));
    qdev_prop_set_uint32(dev, "num-blocks", size / QUARD_STAR_FLASH_SECTOR_SIZE);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);

    memory_region_add_subregion(sysmem, base,
                                sysbus_mmio_get_region(SYS_BUS_DEVICE(dev), 0));
}

static void quard_star_setup_rom_reset_vec(MachineState *machine,
                                           hwaddr flash_base)
{
    uint32_t reset_vec[8];

   /*
    * The reset vector lives at the MROM base (0x1000).  The hart
    * resetvec is 0x1004, so execution starts at reset_vec[1]:
    *
    *   0x1004: lui t0, flash_base[31:12]
    *   0x1008: jr  t0
    */
    assert(QEMU_IS_ALIGNED(flash_base, 4 * KiB));

    reset_vec[0] = 0;
    reset_vec[1] = ((uint32_t)flash_base & 0xfffff000u) | 0x000002b7u;
    reset_vec[2] = 0x00028067;
    reset_vec[3] = reset_vec[4] = reset_vec[5] = 0;
    reset_vec[6] = reset_vec[7] = 0;

    for (size_t i = 0; i < ARRAY_SIZE(reset_vec); i++) {
        reset_vec[i] = cpu_to_le32(reset_vec[i]);
    }

    rom_add_blob_fixed_as("mrom.reset", reset_vec, sizeof(reset_vec),
                          quard_star_memmap[QUARD_STAR_MROM].base,
                          &address_space_memory);
}

static void quard_star_scratch_update_irq(QuardStarState *s)
{
    qemu_set_irq(s->scratch_irq,
                 !!(s->scratch_irq_status & s->scratch_irq_enable & 1));
}

static void quard_star_scratch_timer(void *opaque)
{
    QuardStarState *s = opaque;

    s->scratch_irq_status |= 1;
    s->scratch_timer_count++;
    quard_star_scratch_update_irq(s);

    if (s->scratch_timer_enabled && s->scratch_timer_period_us) {
        timer_mod(s->scratch_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->scratch_timer_period_us * 1000);
    }
}

static void quard_star_scratch_timer_update(QuardStarState *s)
{
    if (s->scratch_timer_enabled && s->scratch_timer_period_us) {
        timer_mod(s->scratch_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->scratch_timer_period_us * 1000);
    } else {
        timer_del(s->scratch_timer);
    }
}

static uint64_t quard_star_scratch_read(void *opaque, hwaddr addr,
                                        unsigned size)
{
    QuardStarState *s = opaque;

    switch (addr) {
    case QUARD_SCRATCH_VERSION:
        return 0x00030000;
    case QUARD_SCRATCH_REG:
        return s->scratch_reg;
    case QUARD_SCRATCH_IRQ_STATUS:
        return s->scratch_irq_status;
    case QUARD_SCRATCH_IRQ_ENABLE:
        return s->scratch_irq_enable;
    case QUARD_SCRATCH_TIMER_PERIOD:
        return s->scratch_timer_period_us;
    case QUARD_SCRATCH_TIMER_ENABLE:
        return s->scratch_timer_enabled;
    case QUARD_SCRATCH_TIMER_COUNT:
        return s->scratch_timer_count;    
    default:
        return 0;
    }
}

static void quard_star_scratch_write(void *opaque, hwaddr addr,
                                     uint64_t value, unsigned size)
{
    QuardStarState *s = opaque;

    switch (addr) {
    case QUARD_SCRATCH_REG:
        s->scratch_reg = value;
        break;
    case QUARD_SCRATCH_IRQ_STATUS:
        s->scratch_irq_status &= ~(uint32_t)value;  /* W1C */
        quard_star_scratch_update_irq(s);
        break;
    case QUARD_SCRATCH_IRQ_ENABLE:
        s->scratch_irq_enable = value & 1;
        quard_star_scratch_update_irq(s);
        break;
    case QUARD_SCRATCH_IRQ_TRIGGER:
        if (value & 1) {
            s->scratch_irq_status |= 1;
            quard_star_scratch_update_irq(s);
        }
        break;
    case QUARD_SCRATCH_TIMER_PERIOD:
        s->scratch_timer_period_us = value;
        quard_star_scratch_timer_update(s);
        break;
    case QUARD_SCRATCH_TIMER_ENABLE:
        s->scratch_timer_enabled = value & 1;
        quard_star_scratch_timer_update(s);
        break;
    }
}

static uint64_t quard_star_gpio_read(void *opaque, hwaddr addr,
                                     unsigned size)
{
    QuardStarState *s = opaque;

    switch (addr) {
    case QUARD_GPIO_DIR:
        return s->gpio_dir;
    case QUARD_GPIO_OUT:
        return s->gpio_out;
    case QUARD_GPIO_IN:
        /* 输出引脚回读输出值，输入引脚回读 QEMU 侧输入值 */
        return (s->gpio_out & s->gpio_dir) |
               (s->gpio_in & ~s->gpio_dir);
    default:
        return 0;
    }
}

static void quard_star_gpio_write(void *opaque, hwaddr addr,
                                  uint64_t value, unsigned size)
{
    QuardStarState *s = opaque;

    switch (addr) {
    case QUARD_GPIO_DIR:
        s->gpio_dir = value;
        break;
    case QUARD_GPIO_OUT:
        s->gpio_out = value;
        break;
    case QUARD_GPIO_IN:
        s->gpio_in = value;
        break;
    }
}

static const MemoryRegionOps quard_star_gpio_ops = {
    .read = quard_star_gpio_read,
    .write = quard_star_gpio_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static const MemoryRegionOps quard_star_scratch_ops = {
    .read = quard_star_scratch_read,
    .write = quard_star_scratch_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void quard_star_machine_init(MachineState *machine)
{
    QuardStarState *s = QUARD_STAR_MACHINE(machine);
    const MemMapEntry *memmap = quard_star_memmap;
    MemoryRegion *sys_mem = get_system_memory();
    MemoryRegion *mask_rom = g_new(MemoryRegion, 1);
    DeviceState *plic;
    char *plic_hart_config;
    DeviceState *i2c_dev;

    /* Initialize CPU harts */
    object_initialize_child(OBJECT(machine), "soc", &s->hart_array,
                            TYPE_RISCV_HART_ARRAY);
    object_property_set_str(OBJECT(&s->hart_array), "cpu-type",
                            machine->cpu_type, &error_abort);
    object_property_set_int(OBJECT(&s->hart_array), "num-harts",
                            machine->smp.cpus, &error_abort);
    object_property_set_int(OBJECT(&s->hart_array), "resetvec",
                            0x1004, &error_abort);
    sysbus_realize(SYS_BUS_DEVICE(&s->hart_array), &error_fatal);

    /* Boot ROM (MROM) */
    memory_region_init_rom(mask_rom, NULL, "quard_star.mrom",
                           memmap[QUARD_STAR_MROM].size, &error_fatal);
    memory_region_add_subregion(sys_mem, memmap[QUARD_STAR_MROM].base,
                                mask_rom);

    /* DRAM */
    memory_region_add_subregion(sys_mem, memmap[QUARD_STAR_DRAM].base,
                                machine->ram);

    /* CLINT (Core Local Interruptor) — per-hart software + timer interrupts */
    riscv_aclint_swi_create(memmap[QUARD_STAR_CLINT].base,
                            0, machine->smp.cpus, false);
    /*
     * provide_rdtime=true connects each hart's time CSR to this MTIMER.
     * OpenSBI reads mtime through MMIO, but U-Boot/Linux also expect the
     * unprivileged rdtime instruction to work.
     */
    riscv_aclint_mtimer_create(
        memmap[QUARD_STAR_CLINT].base + RISCV_ACLINT_SWI_SIZE,
        RISCV_ACLINT_DEFAULT_MTIMER_SIZE, 0, machine->smp.cpus,
        RISCV_ACLINT_DEFAULT_MTIMECMP, RISCV_ACLINT_DEFAULT_MTIME,
        RISCV_ACLINT_DEFAULT_TIMEBASE_FREQ, true);

    /* PLIC (Platform-Level Interrupt Controller) — shared external interrupts */
    plic_hart_config = riscv_plic_hart_config_string(machine->smp.cpus);
    plic = sifive_plic_create(memmap[QUARD_STAR_PLIC].base,
                              plic_hart_config,
                              machine->smp.cpus, 0,
                              QUARD_STAR_PLIC_NUM_SOURCES,
                              QUARD_STAR_PLIC_NUM_PRIORITIES,
                              QUARD_STAR_PLIC_PRIORITY_BASE,
                              QUARD_STAR_PLIC_PENDING_BASE,
                              QUARD_STAR_PLIC_ENABLE_BASE,
                              QUARD_STAR_PLIC_ENABLE_STRIDE,
                              QUARD_STAR_PLIC_CONTEXT_BASE,
                              QUARD_STAR_PLIC_CONTEXT_STRIDE,
                              memmap[QUARD_STAR_PLIC].size);
    g_free(plic_hart_config);

    /* PLIC source 13 for scratch IRQ */
    s->scratch_irq = qdev_get_gpio_in(plic, QUARD_STAR_SCRATCH_IRQ);

    /* virtio-mmio transport for block device, PLIC IRQ 14 */
    sysbus_create_simple("virtio-mmio", 0x10004000,
                         qdev_get_gpio_in(plic, 14));

    /* UART0 — NS16550A, IRQ 10 */
    serial_mm_init(sys_mem, memmap[QUARD_STAR_UART0].base,
        0, qdev_get_gpio_in(plic, QUARD_STAR_UART0_IRQ),
        399193, serial_hd(0), DEVICE_LITTLE_ENDIAN);

    /* UART1 — NS16550A, IRQ 11 */
    serial_mm_init(sys_mem, memmap[QUARD_STAR_UART1].base,
        0, qdev_get_gpio_in(plic, QUARD_STAR_UART1_IRQ),
        399193, serial_hd(1), DEVICE_LITTLE_ENDIAN);

    /* UART2 — NS16550A, IRQ 12 */
    serial_mm_init(sys_mem, memmap[QUARD_STAR_UART2].base,
        0, qdev_get_gpio_in(plic, QUARD_STAR_UART2_IRQ),
        399193, serial_hd(2), DEVICE_LITTLE_ENDIAN);

    /* Scratch MMIO device, 0x10003000 */
    memory_region_init_io(&s->scratch_mem, OBJECT(s),
                          &quard_star_scratch_ops, s,
                          "quard-star.scratch",
                          memmap[QUARD_STAR_SCRATCH].size);
    memory_region_add_subregion(sys_mem, memmap[QUARD_STAR_SCRATCH].base,
                                &s->scratch_mem);
    
    /* Scratch periodic timer */
    s->scratch_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL,
                                    quard_star_scratch_timer, s);

    /* GPIO controller, 0x10005000 */
    memory_region_init_io(&s->gpio_mem, OBJECT(s),
                          &quard_star_gpio_ops, s,
                          "quard-star.gpio",
                          memmap[QUARD_STAR_GPIO].size);
    memory_region_add_subregion(sys_mem, memmap[QUARD_STAR_GPIO].base,
                                &s->gpio_mem);

    /* I2C controller + 24C02 EEPROM, 0x10006000 */
    i2c_dev = sysbus_create_simple("quard-i2c", 0x10006000, NULL);
    at24c_eeprom_init(I2C_BUS(qdev_get_child_bus(i2c_dev, "i2c")), 0x50, 256);

    /* Display controller, 0x10007000, PLIC IRQ 16 */
    sysbus_create_simple("quard-display", 0x10007000, qdev_get_gpio_in(plic, 16));

    /* pflash — 32MB NOR flash for firmware (opensbi, u-boot) */
    quard_star_flash_create(s);
    pflash_cfi01_legacy_drive(s->flash,
                              drive_get(IF_PFLASH, 0, 0));
    quard_star_flash_map(s, sys_mem);

    /* Setup reset vector — jump to pflash base */
    quard_star_setup_rom_reset_vec(machine,
                                   memmap[QUARD_STAR_FLASH].base);
}

static void quard_star_machine_class_init(ObjectClass *oc, void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);

    mc->desc = "Quard-Star RISC-V board (embedded)";
    mc->init = quard_star_machine_init;
    mc->max_cpus = 8;
    mc->default_cpu_type = TYPE_RISCV_CPU_SIFIVE_U54;
    mc->default_ram_id = "quard_star.ram";
    mc->default_ram_size = 512 * MiB;
}

static const TypeInfo quard_star_machine_typeinfo = {
    .name       = MACHINE_TYPE_NAME("quard-star"),
    .parent     = TYPE_MACHINE,
    .class_init = quard_star_machine_class_init,
    .instance_size = sizeof(QuardStarState),
};

static void quard_star_machine_init_register_types(void)
{
    type_register_static(&quard_star_machine_typeinfo);
}

type_init(quard_star_machine_init_register_types)
