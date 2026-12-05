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
#include "qapi/error.h"
#include "hw/boards.h"
#include "hw/loader.h"
#include "hw/sysbus.h"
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

enum {
    QUARD_STAR_DEBUG,
    QUARD_STAR_MROM,
    QUARD_STAR_UART0,
    QUARD_STAR_UART1,
    QUARD_STAR_UART2,
    QUARD_STAR_CLINT,
    QUARD_STAR_PLIC,
    QUARD_STAR_FLASH,
    QUARD_STAR_DRAM,
};

enum {
    QUARD_STAR_UART0_IRQ = 10,
    QUARD_STAR_UART1_IRQ = 11,
    QUARD_STAR_UART2_IRQ = 12,
    QUARD_STAR_PLIC_NUM_SOURCES = 64,
    QUARD_STAR_PLIC_NUM_PRIORITIES = 7,
    QUARD_STAR_PLIC_PRIORITY_BASE = 0x04,
    QUARD_STAR_PLIC_PENDING_BASE = 0x1000,
    QUARD_STAR_PLIC_ENABLE_BASE = 0x2000,
    QUARD_STAR_PLIC_ENABLE_STRIDE = 0x80,
    QUARD_STAR_PLIC_CONTEXT_BASE = 0x200000,
    QUARD_STAR_PLIC_CONTEXT_STRIDE = 0x1000,
};

#define QUARD_STAR_FLASH_SIZE   (32 * MiB)
#define QUARD_STAR_FLASH_SECTOR_SIZE (256 * KiB)

static const MemMapEntry quard_star_memmap[] = {
    [QUARD_STAR_DEBUG]  = {        0x0,      0x100 },
    [QUARD_STAR_MROM]   = {     0x1000,     0xf000 },
    [QUARD_STAR_UART0]  = { 0x10000000,      0x100 },
    [QUARD_STAR_UART1]  = { 0x10001000,      0x100 },
    [QUARD_STAR_UART2]  = { 0x10002000,      0x100 },
    [QUARD_STAR_CLINT]  = {  0x2000000,    0x10000 },
    [QUARD_STAR_PLIC]   = {  0xc000000,  0x4000000 },
    [QUARD_STAR_FLASH]  = { 0x20000000, QUARD_STAR_FLASH_SIZE },
    [QUARD_STAR_DRAM]   = { 0x80000000,        0x0 },
};

struct QuardStarState {
    MachineState parent;
    RISCVHartArrayState hart_array;
    PFlashCFI01 *flash;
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
     * The reset vector is placed at the MROM base (0x1000).
     * It sets up a jump to the pflash base address (0x20000000),
     * where the firmware (opensbi) is loaded.
     *
     * Reset vector code:
     *   0x1000: auipc   t0, 0x20000     ; t0 = pc + (0x20000 << 12) = 0x20000000
     *   0x1004: lui     t0, 0x20000     ; backup for RV64: t0 = 0x20000000
     *   0x1008: jr      t0              ; jump to flash
     */

    /* Build reset vector in little-endian */
    /* auipc t0, 0x20000 => 0x20000297 (for RV32: loads upper immediate relative to PC) */
    reset_vec[1] = 0x200002b7;   /* lui t0, 0x20000 */
    reset_vec[2] = 0x00028067;   /* jr t0 */
    reset_vec[0] = reset_vec[3] = reset_vec[4] = 0;
    reset_vec[5] = reset_vec[6] = reset_vec[7] = 0;

    for (int i = 0; i < 4; i++) {
        reset_vec[i] = cpu_to_le32(reset_vec[i]);
    }

    rom_add_blob_fixed_as("mrom.reset", reset_vec, sizeof(reset_vec),
                          quard_star_memmap[QUARD_STAR_MROM].base,
                          &address_space_memory);
}

static void quard_star_machine_init(MachineState *machine)
{
    QuardStarState *s = QUARD_STAR_MACHINE(machine);
    const MemMapEntry *memmap = quard_star_memmap;
    MemoryRegion *sys_mem = get_system_memory();
    MemoryRegion *mask_rom = g_new(MemoryRegion, 1);
    DeviceState *plic;
    char *plic_hart_config;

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
    mc->default_ram_size = 128 * MiB;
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
