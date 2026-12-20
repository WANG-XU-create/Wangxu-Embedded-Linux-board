# Quard-Star Display 子系统实施计划

> **执行方式：** 每一步都由你手动执行。每个 Task 包含「框架讲解」和「操作步骤 + 自查项」；按 Task 一条消息推进，检查点由你自行核对，遇到报错再把输出贴给我。每个 Task 完成后的检查项通过即可进入下一 Task。
> **设计文档：** `docs/superpowers/specs/2026-12-19-quard-display-design.md`

**目标：** 将系统内存从 128MB 升到 512MB，新增 QEMU `quard-display` 控制器和 Linux DRM/KMS 驱动，实现 1920×1080@60 显示、vblank 中断与 page flip 完成事件，安装 libdrm/modetest 做验证。

**架构：**
- QEMU `quard-display`（MMIO `0x10007000`、PLIC IRQ 16）负责寄存器、帧定时器和 `GraphicHwOps` 显示表面刷新；
- Linux `quard_display.ko` 基于 `drm_simple_display_pipe` + `drm_gem_dma_helper` + `drm_fbdev_dma_setup`，注册 `/dev/dri/card0` 与 `/dev/fb0`；
- 模式来自 DT `display-timings`（1920×1080@60，CEA 1080p60）；
- 内核开 CMA 保证 GEM DMA 连续内存；Buildroot 安装 libdrm + modetest。

**技术栈：** QEMU 8.0.0、Linux 6.6.164、Buildroot 2024.02（libdrm 2.4.120）、RISC-V 工具链。

---

## 约定

```sh
PROJECT=/home/wang/Wangxu-Embedded-Linux-board
CROSS=/opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu
BR=$PROJECT/buildroot-2024.02
OVERLAY=$BR/board/quard-star/rootfs-overlay
```

> 注意：本机 shell 里不要沿用 ARM 的 `ARCH`/`CROSS_COMPILE` 环境变量；内核命令都显式传 `ARCH=riscv CROSS_COMPILE=${CROSS}-`。

---

## Task 1: 系统内存 128MB → 512MB

**Files:**
- Modify: `output/opensbi/quard_star.dts`
- Modify: `output/opensbi/quard_star_linux.dts`
- Modify: `qemu-8.0.0/hw/riscv/quard_star.c`
- Modify: `run.sh`

### 框架讲解（为什么内存大小不止改一处）

512MB 物理内存需要四个层次一致：

1. **QEMU**：`mc->default_ram_size` 决定 `machine->ram` 的 MemoryRegion 大小，也决定 `-m` 缺省值；
2. **run.sh**：`-m 512M` 实际传给 QEMU 的内存大小（会覆盖 default_ram_size）；
3. **固件 DTB**（给 U-Boot/OpenSBI）：`memory@80000000` 的 `reg` 是 U-Boot `fdtdec_setup_memory_banksize()` 读 `ram_size` 的依据；`udomain` 的 `umem` order 是 OpenSBI 域权限覆盖的地址范围（2^order 字节；`base=0x80000000` 对齐 order 29 = 512MB）；
4. **Linux DTB**：`memory@80000000` 的 `reg` 决定 Linux 可见物理内存；`opensbi-domains` 中的 `umem` 在运行时不再使用，但两份 DTB 保持同步以免以后漏改。

`tmem 0x86000000`（2MB 保留区）在 512MB 内仍然有效，不需要移动。

### 1.1 修改两份 DTS

两份文件（`quard_star.dts` 和 `quard_star_linux.dts`）都改：

**① `umem` 的 order：**

```dts
            umem: umem {
                compatible = "opensbi,domain,memregion";
                base = <0x0 0x80000000>;
                order = <29>;
            };
```

（原来是 `<27>`。）

**② `memory@80000000` 的 reg：**

```dts
    memory@80000000 {
        device_type = "memory";
        reg = <0x0 0x80000000 0x0 0x20000000>;
    };
```

（原来是 `<0x0 0x80000000 0x0 0x8000000>`，0x8000000 = 128MB，0x20000000 = 512MB。）

### 1.2 修改 QEMU 默认内存

`qemu-8.0.0/hw/riscv/quard_star.c` 的 `quard_star_machine_class_init`：

```c
    mc->default_ram_size = 512 * MiB;
```

（原为 `128 * MiB`；`#include "qemu/units.h"` 已有 `MiB` 宏。）

### 1.3 修改 run.sh

`run.sh` 第 6 行：

```sh
  -m 512M \
```

### 1.4 重新构建与打包

```sh
cd $PROJECT/qemu-8.0.0/build
ninja -j$(nproc) && ninja install

cd $PROJECT/output/lowlevelboot
dtc -I dts -O dtb ../opensbi/quard_star.dts -o quard_star.dtb
dtc -I dts -O dtb ../opensbi/quard_star_linux.dts -o quard_star_linux.dtb

dd if=/dev/zero of=dtb_pad.bin bs=1k count=16
dd if=quard_star.dtb of=dtb_pad.bin conv=notrunc
dd if=dtb_pad.bin of=fw_uboot.bin conv=notrunc bs=1k seek=516

dd if=/dev/zero of=linux_dtb_pad.bin bs=1k count=16
dd if=quard_star_linux.dtb of=linux_dtb_pad.bin conv=notrunc
dd if=linux_dtb_pad.bin of=fw_uboot.bin conv=notrunc bs=1k seek=536
```

### 1.5 自查

启动 `./run.sh`，在 Buildroot 登录后执行：

```sh
cat /proc/meminfo | head -1
```

预期 `MemTotal` 约 490000–520000 kB（512MB 减去内核/保留区）。也可以 `cat /proc/device-tree/memory@80000000/reg` 应该能看到 `0x20000000`（按大端字节看，`hexdump -C` 第 8–11 字节为 `20 00 00 00`）。U-Boot 启动时 logs 里 `DRAM:` 一行也应为 512 MiB。

---

## Task 2: QEMU `quard-display` 控制器

**Files:**
- Create: `qemu-8.0.0/hw/display/quard_display.c`
- Modify: `qemu-8.0.0/hw/display/Kconfig`
- Modify: `qemu-8.0.0/hw/display/meson.build`
- Modify: `qemu-8.0.0/hw/riscv/Kconfig`
- Modify: `qemu-8.0.0/hw/riscv/quard_star.c`

### 框架讲解（QEMU 显示设备与 Linux 显示驱动的对应关系）

QEMU 的显示设备模型分两部分：

1. **MMIO 寄存器部分**：`MemoryRegionOps`，guest 通过读写寄存器配置控制器（尺寸、stride、格式、帧缓冲物理地址、使能、中断）。
2. **输出 refresh 部分**：`GraphicHwOps` + `QemuConsole`。QEMU UI 或 `screendump` 触发 `graphic_hw_update()` → 调用设备的 `gfx_update()`；设备读取 guest 物理内存中的 framebuffer，转换成 `DisplaySurface`（`PIXMAN_x8r8g8b8`），然后 `dpy_gfx_update()` 通知 UI 重绘。

QEMU 侧用 **帧定时器** 模拟 60Hz 的 VSYNC：定时器到期 → 置 `STATUS.VSYNC`、`VSYNC_CNT++`、拉高 IRQ 线（PLIC source 16）→ Linux 驱动的 ISR 调 `drm_crtc_handle_vblank()`。这对应真实硬件的 VSYNC 中断。

`framebuffer_update_memory_section()` + `framebuffer_update_display()` 是 QEMU 提供的通用 framebuffer 扫描 helper：它按 `DIRTY_MEMORY_VGA` 脏位只重画脏行，减少 1080p 刷新开销；`invalidate` 时全屏重画。

### 2.1 新建 `hw/display/quard_display.c`

写入以下完整内容：

```c
/*
 * Quard-Star Display Controller
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Register model (4KB @ 0x10007000):
 *   0x00 ID          : 0x51534450 ("QSDP")
 *   0x04 CTRL        : bit0 ENABLE
 *   0x08 STATUS      : bit0 VSYNC (read-to-clear)
 *   0x0c WIDTH       : visible width in pixels
 *   0x10 HEIGHT      : visible height in pixels
 *   0x14 STRIDE      : bytes per line
 *   0x18 FORMAT      : 0 = XRGB8888, 1 = RGB565
 *   0x1c FB_BASE     : framebuffer physical base (32-bit)
 *   0x20 VSYNC_CNT   : frame counter
 *   0x24 IRQ_STATUS  : bit0 VSYNC pending (W1C)
 *   0x28 IRQ_ENABLE  : bit0 VSYNC IRQ enable
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qemu/bswap.h"
#include "qapi/error.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "ui/console.h"
#include "ui/pixel_ops.h"
#include "framebuffer.h"
#include "qom/object.h"

#define TYPE_QUARD_DISPLAY "quard-display"
OBJECT_DECLARE_SIMPLE_TYPE(QuardDisplayState, QUARD_DISPLAY)

#define QUARD_DISP_ID           0x00
#define QUARD_DISP_CTRL         0x04
#define QUARD_DISP_STATUS       0x08
#define QUARD_DISP_WIDTH        0x0c
#define QUARD_DISP_HEIGHT       0x10
#define QUARD_DISP_STRIDE       0x14
#define QUARD_DISP_FORMAT       0x18
#define QUARD_DISP_FB_BASE      0x1c
#define QUARD_DISP_VSYNC_CNT    0x20
#define QUARD_DISP_IRQ_STATUS   0x24
#define QUARD_DISP_IRQ_ENABLE   0x28

#define QUARD_DISP_CTRL_ENABLE      BIT(0)
#define QUARD_DISP_STATUS_VSYNC     BIT(0)
#define QUARD_DISP_IRQ_VSYNC        BIT(0)

#define QUARD_DISP_ID_VALUE     0x51534450
#define QUARD_DISP_MAX_DIM      4096
#define QUARD_DISP_FMT_XRGB8888 0
#define QUARD_DISP_FMT_RGB565   1

#define QUARD_DISP_DEFAULT_PERIOD_US 16666

struct QuardDisplayState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    QemuConsole *con;
    QEMUTimer *frame_timer;

    MemoryRegionSection fbsection;
    bool invalidate;

    uint32_t ctrl;
    uint32_t status;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
    uint32_t fb_base;
    uint32_t vsync_cnt;
    uint32_t irq_status;
    uint32_t irq_enable;
    uint32_t frame_period_us;
};

static bool quard_display_valid(const QuardDisplayState *s)
{
    if (!(s->ctrl & QUARD_DISP_CTRL_ENABLE))
        return false;
    if (s->width == 0 || s->height == 0)
        return false;
    if (s->width > QUARD_DISP_MAX_DIM || s->height > QUARD_DISP_MAX_DIM)
        return false;
    if (s->fb_base == 0)
        return false;
    if (s->format == QUARD_DISP_FMT_XRGB8888) {
        if (s->stride < s->width * 4)
            return false;
    } else if (s->format == QUARD_DISP_FMT_RGB565) {
        if (s->stride < s->width * 2)
            return false;
    } else {
        return false;
    }
    return true;
}

static void quard_display_update_irq(QuardDisplayState *s)
{
    qemu_set_irq(s->irq, !!(s->irq_status & s->irq_enable & QUARD_DISP_IRQ_VSYNC));
}

static void quard_display_timer(void *opaque)
{
    QuardDisplayState *s = opaque;

    s->status |= QUARD_DISP_STATUS_VSYNC;
    s->vsync_cnt++;
    if (s->irq_enable & QUARD_DISP_IRQ_VSYNC) {
        s->irq_status |= QUARD_DISP_IRQ_VSYNC;
        quard_display_update_irq(s);
    }

    if (quard_display_valid(s)) {
        timer_mod(s->frame_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->frame_period_us * 1000);
    }
}

static void quard_display_timer_update(QuardDisplayState *s)
{
    if (quard_display_valid(s)) {
        timer_mod(s->frame_timer,
                  qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->frame_period_us * 1000);
    } else {
        timer_del(s->frame_timer);
        s->status &= ~QUARD_DISP_STATUS_VSYNC;
    }
}

static uint64_t quard_display_read(void *opaque, hwaddr offset, unsigned size)
{
    QuardDisplayState *s = opaque;

    switch (offset) {
    case QUARD_DISP_ID:
        return QUARD_DISP_ID_VALUE;
    case QUARD_DISP_CTRL:
        return s->ctrl;
    case QUARD_DISP_STATUS:
        /* read-to-clear pulse */
        {
            uint32_t st = s->status;
            s->status &= ~QUARD_DISP_STATUS_VSYNC;
            return st;
        }
    case QUARD_DISP_WIDTH:
        return s->width;
    case QUARD_DISP_HEIGHT:
        return s->height;
    case QUARD_DISP_STRIDE:
        return s->stride;
    case QUARD_DISP_FORMAT:
        return s->format;
    case QUARD_DISP_FB_BASE:
        return s->fb_base;
    case QUARD_DISP_VSYNC_CNT:
        return s->vsync_cnt;
    case QUARD_DISP_IRQ_STATUS:
        return s->irq_status;
    case QUARD_DISP_IRQ_ENABLE:
        return s->irq_enable;
    default:
        return 0;
    }
}

static void quard_display_write(void *opaque, hwaddr offset,
                                uint64_t value, unsigned size)
{
    QuardDisplayState *s = opaque;

    switch (offset) {
    case QUARD_DISP_CTRL:
        s->ctrl = value & QUARD_DISP_CTRL_ENABLE;
        quard_display_timer_update(s);
        break;
    case QUARD_DISP_WIDTH:
        if (value <= QUARD_DISP_MAX_DIM) {
            s->width = value;
            s->invalidate = true;
        }
        quard_display_timer_update(s);
        break;
    case QUARD_DISP_HEIGHT:
        if (value <= QUARD_DISP_MAX_DIM) {
            s->height = value;
            s->invalidate = true;
        }
        quard_display_timer_update(s);
        break;
    case QUARD_DISP_STRIDE:
        s->stride = value;
        s->invalidate = true;
        break;
    case QUARD_DISP_FORMAT:
        s->format = value;
        s->invalidate = true;
        break;
    case QUARD_DISP_FB_BASE:
        s->fb_base = value;
        s->invalidate = true;
        break;
    case QUARD_DISP_IRQ_STATUS:
        /* W1C */
        s->irq_status &= ~(uint32_t)value;
        quard_display_update_irq(s);
        break;
    case QUARD_DISP_IRQ_ENABLE:
        s->irq_enable = value & QUARD_DISP_IRQ_VSYNC;
        quard_display_update_irq(s);
        break;
    default:
        break;
    }
}

static const MemoryRegionOps quard_display_ops = {
    .read = quard_display_read,
    .write = quard_display_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void quard_draw_line_xrgb8888(void *opaque, uint8_t *d,
                                     const uint8_t *s, int width,
                                     int deststep)
{
    int i;

    for (i = 0; i < width; i++) {
        uint32_t px = ldl_le_p(s + i * 4);
        uint8_t r = (px >> 16) & 0xff;
        uint8_t g = (px >> 8) & 0xff;
        uint8_t b = px & 0xff;
        ((uint32_t *)d)[0] = rgb_to_pixel32(r, g, b);
        d += 4;
    }
}

static void quard_draw_line_rgb565(void *opaque, uint8_t *d,
                                   const uint8_t *s, int width,
                                   int deststep)
{
    int i;

    for (i = 0; i < width; i++) {
        uint16_t px = lduw_le_p(s + i * 2);
        uint8_t r = (px >> 11) & 0x1f;
        uint8_t g = (px >> 5) & 0x3f;
        uint8_t b = px & 0x1f;
        r = (r << 3) | (r >> 2);
        g = (g << 2) | (g >> 4);
        b = (b << 3) | (b >> 2);
        ((uint32_t *)d)[0] = rgb_to_pixel32(r, g, b);
        d += 4;
    }
}

static void quard_display_invalidate(void *opaque)
{
    QuardDisplayState *s = opaque;

    s->invalidate = true;
    if (quard_display_valid(s)) {
        qemu_console_resize(s->con, s->width, s->height);
    }
}

static void quard_display_update(void *opaque)
{
    QuardDisplayState *s = opaque;
    SysBusDevice *sbd = SYS_BUS_DEVICE(s);
    DisplaySurface *surface;
    drawfn fn;
    int first = 0, last = 0;

    if (!quard_display_valid(s)) {
        return;
    }

    surface = qemu_console_surface(s->con);
    if (surface_width(surface) != s->width ||
        surface_height(surface) != s->height) {
        qemu_console_resize(s->con, s->width, s->height);
        s->invalidate = true;
        surface = qemu_console_surface(s->con);
    }

    fn = (s->format == QUARD_DISP_FMT_RGB565) ?
         quard_draw_line_rgb565 : quard_draw_line_xrgb8888;

    if (s->invalidate) {
        framebuffer_update_memory_section(&s->fbsection,
                                          sysbus_address_space(sbd),
                                          s->fb_base, s->height, s->stride);
    }

    framebuffer_update_display(surface, &s->fbsection,
                               s->width, s->height, s->stride,
                               surface_stride(surface), 0,
                               s->invalidate, fn, s, &first, &last);

    if (first >= 0) {
        dpy_gfx_update(s->con, 0, first, s->width, last - first + 1);
    }
    s->invalidate = false;
}

static const GraphicHwOps quard_display_gfx_ops = {
    .invalidate = quard_display_invalidate,
    .gfx_update = quard_display_update,
};

static void quard_display_reset(DeviceState *dev)
{
    QuardDisplayState *s = QUARD_DISPLAY(dev);

    timer_del(s->frame_timer);
    s->ctrl = 0;
    s->status = 0;
    s->width = 0;
    s->height = 0;
    s->stride = 0;
    s->format = 0;
    s->fb_base = 0;
    s->vsync_cnt = 0;
    s->irq_status = 0;
    s->irq_enable = 0;
    s->invalidate = false;
    quard_display_update_irq(s);
}

static void quard_display_realize(DeviceState *dev, Error **errp)
{
    QuardDisplayState *s = QUARD_DISPLAY(dev);

    memory_region_init_io(&s->iomem, OBJECT(s), &quard_display_ops, s,
                          "quard-display", 0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);

    s->frame_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, quard_display_timer, s);
    s->con = graphic_console_init(dev, 0, &quard_display_gfx_ops, s);
}

static Property quard_display_props[] = {
    DEFINE_PROP_UINT32("frame_period_us", QuardDisplayState,
                       frame_period_us, QUARD_DISP_DEFAULT_PERIOD_US),
    DEFINE_PROP_END_OF_LIST(),
};

static void quard_display_class_init(ObjectClass *oc, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);

    set_bit(DEVICE_CATEGORY_DISPLAY, dc->categories);
    dc->realize = quard_display_realize;
    dc->reset = quard_display_reset;
    device_class_set_props(dc, quard_display_props);
}

static const TypeInfo quard_display_info = {
    .name          = TYPE_QUARD_DISPLAY,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(QuardDisplayState),
    .class_init    = quard_display_class_init,
};

static void quard_display_register_types(void)
{
    type_register_static(&quard_display_info);
}

type_init(quard_display_register_types)
```

### 2.2 修改 `hw/display/Kconfig`

在文件末尾追加：

```text
config QUARD_DISPLAY
    bool
    select FRAMEBUFFER
```

### 2.3 修改 `hw/display/meson.build`

在 `PL110` 行附近（或任意 `softmmu_ss.add` 行后）追加：

```meson
softmmu_ss.add(when: 'CONFIG_QUARD_DISPLAY', if_true: files('quard_display.c'))
```

### 2.4 修改 `hw/riscv/Kconfig`

`config QUARD_STAR` 增加：

```text
    select QUARD_DISPLAY
```

### 2.5 修改 `hw/riscv/quard_star.c` 接入设备

在 `quard_star_machine_init()` 的 GPIO 初始化块之后、pflash 初始化之前插入：

```c
    /* Display controller, 0x10007000, PLIC IRQ 16 */
    sysbus_create_simple("quard-display", 0x10007000,
                         qdev_get_gpio_in(plic, 16));
```

### 2.6 编译

```sh
cd $PROJECT/qemu-8.0.0/build
ninja -j$(nproc)
ninja install
```

### 2.7 自查

```sh
strings $PROJECT/output/qemu/bin/qemu-system-riscv64 | grep -m1 '^quard-display$'
```

以及启动冒烟（8 秒超时）

```sh
cd $PROJECT && timeout 8 ./run.sh >/tmp/display-smoke.log 2>&1; echo exit=$?
grep -i 'error' /tmp/display-smoke.log | head
```

预期 `exit=124`（timeout 杀掉），无 QEMU 报错。

---

## Task 3: 设备树（display 节点 + 时序）

**Files:**
- Modify: `output/opensbi/quard_star.dts`
- Modify: `output/opensbi/quard_star_linux.dts`
- Modify（重新生成）: `output/lowlevelboot/fw_uboot.bin`

### 框架讲解

`display-timings` 是 Linux OF 显示时序的标准描述（`drivers/video/of_display_timing.c`），`drm` 的 `of_get_drm_display_mode()` 会把它转成 `struct drm_display_mode`。`hsync-active`/`vsync-active` 1 表示正极性（1080p60 的 CEA 时序为正极性）。`pixelclk-active` 同样按数据手册约定，1 表示上升沿采样；本驱动只使用模式本身（宽高/时序），极性字段用于模式校验与 `mode->flags`。

### 3.1 两份 DTS 做同样的修改

**① 在 `chosen/opensbi-domains` 的 `i2c_mem` 块之后插入：**

```dts
            display_mem: display_mem {
                compatible = "opensbi,domain,memregion";
                base = <0x0 0x10007000>;
                order = <12>;
                mmio;
                devices = <&display>;
            };
```

**② `udomain` 的 `regions` 列表中，`<&i2c_mem 0x3f>,` 之后插入：**

```dts
                    <&display_mem 0x3f>,
```

**③ `soc` 节点的 `i2c0` 块之后插入：**

```dts
        display: display@10007000 {
            compatible = "quard,display";
            reg = <0x0 0x10007000 0x0 0x1000>;
            interrupt-parent = <&plic>;
            interrupts = <16>;
            display-timings {
                native-mode = <&timing0>;
                timing0: timing0 {
                    clock-frequency = <148500000>;
                    hactive = <1920>;
                    vactive = <1080>;
                    hfront-porch = <88>;
                    hsync-len = <44>;
                    hback-porch = <148>;
                    vfront-porch = <4>;
                    vsync-len = <5>;
                    vback-porch = <36>;
                    hsync-active = <1>;
                    vsync-active = <1>;
                    de-active = <1>;
                    pixelclk-active = <1>;
                };
            };
        };
```

### 3.2 编译打包

```sh
cd $PROJECT/output/lowlevelboot

dtc -I dts -O dtb ../opensbi/quard_star.dts -o quard_star.dtb
dtc -I dts -O dtb ../opensbi/quard_star_linux.dts -o quard_star_linux.dtb

dd if=/dev/zero of=dtb_pad.bin bs=1k count=16
dd if=quard_star.dtb of=dtb_pad.bin conv=notrunc
dd if=dtb_pad.bin of=fw_uboot.bin conv=notrunc bs=1k seek=516

dd if=/dev/zero of=linux_dtb_pad.bin bs=1k count=16
dd if=quard_star_linux.dtb of=linux_dtb_pad.bin conv=notrunc
dd if=linux_dtb_pad.bin of=fw_uboot.bin conv=notrunc bs=1k seek=536
```

### 3.3 自查

```sh
dtc -I dtb -O dts $PROJECT/output/lowlevelboot/quard_star_linux.dtb | grep -A22 'display@10007000'
```

启动到 Buildroot 后：

```sh
cat /proc/device-tree/soc/display@10007000/compatible; echo
ls /proc/device-tree/soc/display@10007000/display-timings/
cat /proc/device-tree/soc/display@10007000/display-timings/timing0/hactive
```

预期 `quard,display`，`timing0` 目录存在，`hactive` 为 1920。

---

## Task 4: 内核配置 CMA + 重编 Image/modules

**Files:**
- Modify: `linux/linux-6.6.164/.config`
- Build: `linux/linux-6.6.164/arch/riscv/boot/Image`
- Build: 内核 `.ko` 模块
- Modify: `output/lowlevelboot/fw_uboot.bin`（Image 写入 pflash 0x400000）

### 框架讲解（为什么需要 CMA）

`drm_gem_dma_helper` 分配显存用 `dma_alloc_wc()`（RISC-V `ARCH_DMA_DEFAULT_COHERENT=y`，实际是 coherent 分配）。`dma_direct_alloc()` 在没有 CMA 时回落到 `alloc_pages_node()`，要求**物理连续**内存；1080p XRGB8888 是 8.29MB，阶数 12 的连续页在系统启动后很难拿到，会 `-ENOMEM`。CMA（Contiguous Memory Allocator）在启动时预留一块连续物理内存，分配时可迁移其中的可移动页，保证 `dma_alloc_contiguous()` 成功。RISC-V 的 `arch/riscv/mm/init.c` 已经调用 `dma_contiguous_reserve()`，打开 `CONFIG_CMA` + `CONFIG_DMA_CMA` 即可生效。

### 4.1 打开内核配置

```sh
cd $PROJECT/linux/linux-6.6.164
./scripts/config --enable CMA
./scripts/config --enable DMA_CMA
./scripts/config --set-val CMA_SIZE_MBYTES 64
make ARCH=riscv CROSS_COMPILE=${CROSS}- olddefconfig
grep -E '^CONFIG_(CMA|DMA_CMA|CMA_SIZE_MBYTES|DRM|DRM_KMS_HELPER|DRM_GEM_DMA_HELPER|DRM_FBDEV_EMULATION|FRAMEBUFFER_CONSOLE)=' .config
```

自查：

- `CONFIG_CMA=y`
- `CONFIG_DMA_CMA=y`
- `CONFIG_CMA_SIZE_MBYTES=64`
- `CONFIG_DRM=m`、`CONFIG_DRM_KMS_HELPER=m`、`CONFIG_DRM_GEM_DMA_HELPER=m`、`CONFIG_DRM_FBDEV_EMULATION=y`、`CONFIG_FRAMEBUFFER_CONSOLE=y` 保持原值。

### 4.2 编译 Image 和模块

```sh
cd $PROJECT/linux/linux-6.6.164
make ARCH=riscv CROSS_COMPILE=${CROSS}- -j$(nproc) Image
make ARCH=riscv CROSS_COMPILE=${CROSS}- -j$(nproc) modules
```

### 4.3 核对 Image 大小并写入 pflash

```sh
cd $PROJECT/linux/linux-6.6.164
stat -c '%s %n' arch/riscv/boot/Image
od -An -tx8 -j 8 -N 16 arch/riscv/boot/Image
```

自查：

- 文件大小 < `0x1500000`（21MB）；
- 头里的 `image_size` 满足 `0x80200000 + image_size < 0x82000000`。

写入：

```sh
dd if=$PROJECT/linux/linux-6.6.164/arch/riscv/boot/Image \
   of=$PROJECT/output/lowlevelboot/fw_uboot.bin \
   conv=notrunc bs=1k seek=4096 status=none
```

### 4.4 核对关键模块存在

```sh
ls -l $PROJECT/linux/linux-6.6.164/drivers/gpu/drm/drm.ko \
      $PROJECT/linux/linux-6.6.164/drivers/gpu/drm/drm_kms_helper.ko \
      $PROJECT/linux/linux-6.6.164/drivers/gpu/drm/drm_dma_helper.ko \
      $PROJECT/linux/linux-6.6.164/drivers/gpu/drm/drm_panel_orientation_quirks.ko \
      $PROJECT/linux/linux-6.6.164/drivers/video/backlight/backlight.ko
```

全部存在即可；若 `drm*.ko` 因配置变化没生成，`make modules` 会重新产出。

---

## Task 5: Linux DRM/KMS 驱动 `drivers/quard_display/`

**Files:**
- Create: `drivers/quard_display/Makefile`
- Create: `drivers/quard_display/quard_display.c`

### 框架讲解（驱动如何嵌进 DRM core）

`drm_simple_display_pipe_init()` 一次性创建并注册 plane、crtc、encoder，并把 connector 挂到 encoder 上。驱动只需实现 `drm_simple_display_pipe_funcs` 的 **enable / disable / update / mode_valid / enable_vblank / disable_vblank** 六个回调。传入格式数组 `DRM_FORMAT_XRGB8888`/`DRM_FORMAT_RGB565`，core 会自动把这些格式暴露给用户态。

`drmm_*` 系列（`drmm_mode_config_init`、`drmm_connector_init`、`devm_drm_dev_alloc`）是 DRM 框架的托管资源：probe 失败或驱动卸载时自动释放，所以我们的驱动不需要手写大量 cleanup。

GEM 显存通过 `DRM_GEM_DMA_DRIVER_OPS`（`dumb_create` + `gem_prime_import_sg_table`）+ `DEFINE_DRM_GEM_DMA_FOPS`（`drm_open/ioctl/mmap` 等）接入 core。`update()` 里从 `drm_fb_dma_get_gem_obj(fb, 0)->dma_addr` 拿到显存的 DMA/物理地址写入 `FB_BASE`。

`drm_fbdev_dma_setup()` 在 `drm_dev_register()` 之后调用，它会创建一个 fbdev 兼容设备 `/dev/fb0`，并让 fbcon 接管图形控制台。

vblank：`drm_vblank_init(drm, 1)` 告诉 core "我们支持 vblank 中断"。`update()` 里把 `crtc_state->event` 用 `drm_crtc_arm_vblank_event()` 挂到下一个 vblank；ISR 里 `drm_crtc_handle_vblank()` 触发 core 发送 `DRM_EVENT_FLIP_COMPLETE`。`enable()` 末尾 `drm_crtc_vblank_on()`、`disable()` 开头 `drm_crtc_vblank_off()` 让 vblank 计数与硬件开关同步。

### 5.1 创建目录和 Makefile

```sh
mkdir -p $PROJECT/drivers/quard_display
```

`drivers/quard_display/Makefile`（命令行的 Tab 不能丢）：

```make
obj-m := quard_display.o

KDIR ?= /home/wang/Wangxu-Embedded-Linux-board/linux/linux-6.6.164
PWD  := $(shell pwd)

ARCH := riscv
CROSS_COMPILE := /opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu-

all:
	$(MAKE) -C $(KDIR) M=$(PWD) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean
```

### 5.2 创建 `drivers/quard_display/quard_display.c`

完整内容如下：

```c
// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/err.h>
#include <linux/dma-mapping.h>
#include <linux/spinlock.h>
#include <video/of_display_timing.h>

#include <drm/drm_atomic_helper.h>
#include <drm/drm_atomic_state_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_drv.h>
#include <drm/drm_fb_dma_helper.h>
#include <drm/drm_fbdev_dma.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_managed.h>
#include <drm/drm_modes.h>
#include <drm/drm_modeset_helper_vtables.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <drm/drm_vblank.h>

#define QUARD_DISP_ID           0x00
#define QUARD_DISP_CTRL         0x04
#define QUARD_DISP_STATUS       0x08
#define QUARD_DISP_WIDTH        0x0c
#define QUARD_DISP_HEIGHT       0x10
#define QUARD_DISP_STRIDE       0x14
#define QUARD_DISP_FORMAT       0x18
#define QUARD_DISP_FB_BASE      0x1c
#define QUARD_DISP_VSYNC_CNT    0x20
#define QUARD_DISP_IRQ_STATUS   0x24
#define QUARD_DISP_IRQ_ENABLE   0x28

#define QUARD_DISP_CTRL_ENABLE      BIT(0)
#define QUARD_DISP_IRQ_VSYNC        BIT(0)
#define QUARD_DISP_FMT_XRGB8888     0
#define QUARD_DISP_FMT_RGB565       1

#define QUARD_DISP_MAX_WIDTH        1920
#define QUARD_DISP_MAX_HEIGHT       1080

struct quard_display {
    struct drm_device drm;
    void __iomem *base;
    int irq;
    struct drm_simple_display_pipe pipe;
    struct drm_connector connector;
    struct drm_display_mode mode;
    bool enabled;
};

static inline struct quard_display *drm_to_quard(struct drm_device *drm)
{
    return container_of(drm, struct quard_display, drm);
}

static inline struct quard_display *pipe_to_quard(struct drm_simple_display_pipe *pipe)
{
    return container_of(pipe, struct quard_display, pipe);
}

static const u32 quard_display_formats[] = {
    DRM_FORMAT_XRGB8888,
    DRM_FORMAT_RGB565,
};

/* ---------- pipe callbacks ---------- */

static enum drm_mode_status
quard_display_mode_valid(struct drm_simple_display_pipe *pipe,
                         const struct drm_display_mode *mode)
{
    struct quard_display *priv = pipe_to_quard(pipe);

    if (mode->hdisplay != priv->mode.hdisplay ||
        mode->vdisplay != priv->mode.vdisplay)
        return MODE_NOMODE;

    return MODE_OK;
}

static void quard_display_enable(struct drm_simple_display_pipe *pipe,
                                 struct drm_crtc_state *crtc_state,
                                 struct drm_plane_state *plane_state)
{
    struct quard_display *priv = pipe_to_quard(pipe);
    struct drm_display_mode *mode = &crtc_state->adjusted_mode;
    struct drm_framebuffer *fb = plane_state->fb;
    u32 format = QUARD_DISP_FMT_XRGB8888;
    u32 stride = mode->hdisplay * 4;

    if (fb) {
        if (fb->format->format == DRM_FORMAT_RGB565)
            format = QUARD_DISP_FMT_RGB565;
        stride = fb->pitches[0];
    }

    writel(mode->hdisplay, priv->base + QUARD_DISP_WIDTH);
    writel(mode->vdisplay, priv->base + QUARD_DISP_HEIGHT);
    writel(stride, priv->base + QUARD_DISP_STRIDE);
    writel(format, priv->base + QUARD_DISP_FORMAT);
    writel(QUARD_DISP_IRQ_VSYNC, priv->base + QUARD_DISP_IRQ_ENABLE);
    writel(QUARD_DISP_CTRL_ENABLE, priv->base + QUARD_DISP_CTRL);

    priv->enabled = true;
    drm_crtc_vblank_on(&pipe->crtc);
}

static void quard_display_disable(struct drm_simple_display_pipe *pipe)
{
    struct quard_display *priv = pipe_to_quard(pipe);

    drm_crtc_vblank_off(&pipe->crtc);
    writel(0, priv->base + QUARD_DISP_CTRL);
    writel(0, priv->base + QUARD_DISP_IRQ_ENABLE);
    priv->enabled = false;
}

static void quard_display_update(struct drm_simple_display_pipe *pipe,
                                 struct drm_plane_state *old_state)
{
    struct quard_display *priv = pipe_to_quard(pipe);
    struct drm_crtc *crtc = &pipe->crtc;
    struct drm_plane_state *pstate = pipe->plane.state;
    struct drm_framebuffer *fb = pstate->fb;
    struct drm_pending_vblank_event *event = crtc->state->event;

    if (fb) {
        dma_addr_t addr = drm_fb_dma_get_gem_addr(fb, pstate, 0);
        writel(lower_32_bits(addr), priv->base + QUARD_DISP_FB_BASE);
    }

    if (event) {
        crtc->state->event = NULL;
        spin_lock_irq(&crtc->dev->event_lock);
        if (crtc->state->active && drm_crtc_vblank_get(crtc) == 0)
            drm_crtc_arm_vblank_event(crtc, event);
        else
            drm_crtc_send_vblank_event(crtc, event);
        spin_unlock_irq(&crtc->dev->event_lock);
    }
}

static int quard_display_enable_vblank(struct drm_simple_display_pipe *pipe)
{
    struct quard_display *priv = pipe_to_quard(pipe);

    writel(QUARD_DISP_IRQ_VSYNC, priv->base + QUARD_DISP_IRQ_ENABLE);
    return 0;
}

static void quard_display_disable_vblank(struct drm_simple_display_pipe *pipe)
{
    struct quard_display *priv = pipe_to_quard(pipe);

    writel(0, priv->base + QUARD_DISP_IRQ_ENABLE);
}

static const struct drm_simple_display_pipe_funcs quard_display_pipe_funcs = {
    .mode_valid = quard_display_mode_valid,
    .enable = quard_display_enable,
    .disable = quard_display_disable,
    .update = quard_display_update,
    .enable_vblank = quard_display_enable_vblank,
    .disable_vblank = quard_display_disable_vblank,
};

/* ---------- connector ---------- */

static int quard_display_connector_get_modes(struct drm_connector *connector)
{
    struct quard_display *priv = drm_to_quard(connector->dev);
    struct drm_display_mode *mode;

    mode = drm_mode_duplicate(connector->dev, &priv->mode);
    if (!mode)
        return 0;

    mode->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
    drm_mode_probed_add(connector, mode);
    return 1;
}

static const struct drm_connector_helper_funcs quard_connector_helper_funcs = {
    .get_modes = quard_display_connector_get_modes,
};

static const struct drm_connector_funcs quard_connector_funcs = {
    .reset = drm_atomic_helper_connector_reset,
    .fill_modes = drm_helper_probe_single_connector_modes,
    .atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
    .atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

/* ---------- IRQ ---------- */

static irqreturn_t quard_display_irq(int irq, void *data)
{
    struct quard_display *priv = data;
    u32 status;

    status = readl(priv->base + QUARD_DISP_IRQ_STATUS);
    if (!(status & QUARD_DISP_IRQ_VSYNC))
        return IRQ_NONE;

    writel(status, priv->base + QUARD_DISP_IRQ_STATUS);
    drm_crtc_handle_vblank(&priv->pipe.crtc);
    return IRQ_HANDLED;
}

/* ---------- DRM driver ---------- */

static const struct drm_mode_config_funcs quard_mode_config_funcs = {
    .fb_create = drm_gem_fb_create,
    .atomic_check = drm_atomic_helper_check,
    .atomic_commit = drm_atomic_helper_commit,
};

DEFINE_DRM_GEM_DMA_FOPS(quard_display_fops);

static const struct drm_driver quard_display_driver = {
    .driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
    .name = "quard-display",
    .desc = "Quard-Star Display Controller",
    .date = "20261219",
    .major = 1,
    .minor = 0,
    .patchlevel = 0,
    .fops = &quard_display_fops,
    DRM_GEM_DMA_DRIVER_OPS,
};

/* ---------- probe / remove ---------- */

static int quard_display_probe(struct platform_device *pdev)
{
    struct quard_display *priv;
    struct drm_device *drm;
    int ret;

    priv = devm_drm_dev_alloc(&pdev->dev, &quard_display_driver,
                              struct quard_display, drm);
    if (IS_ERR(priv))
        return PTR_ERR(priv);
    drm = &priv->drm;

    priv->base = devm_platform_ioremap_resource(pdev, 0);
    if (IS_ERR(priv->base))
        return PTR_ERR(priv->base);

    priv->irq = platform_get_irq(pdev, 0);
    if (priv->irq < 0)
        return priv->irq;

    ret = dma_set_mask_and_coherent(drm->dev, DMA_BIT_MASK(32));
    if (ret)
        return ret;

    ret = of_get_drm_display_mode(pdev->dev.of_node, &priv->mode, NULL,
                                  OF_USE_NATIVE_MODE);
    if (ret) {
        dev_err(&pdev->dev, "failed to get display mode from DT: %d\n", ret);
        return ret;
    }

    ret = drmm_mode_config_init(drm);
    if (ret)
        return ret;

    drm->mode_config.min_width = 0;
    drm->mode_config.min_height = 0;
    drm->mode_config.max_width = QUARD_DISP_MAX_WIDTH;
    drm->mode_config.max_height = QUARD_DISP_MAX_HEIGHT;
    drm->mode_config.preferred_depth = 32;
    drm->mode_config.funcs = &quard_mode_config_funcs;

    ret = drmm_connector_init(drm, &priv->connector, &quard_connector_funcs,
                              DRM_MODE_CONNECTOR_DPI, NULL);
    if (ret) {
        dev_err(&pdev->dev, "failed to init connector: %d\n", ret);
        return ret;
    }
    drm_connector_helper_add(&priv->connector, &quard_connector_helper_funcs);

    ret = drm_simple_display_pipe_init(drm, &priv->pipe,
                                       &quard_display_pipe_funcs,
                                       quard_display_formats,
                                       ARRAY_SIZE(quard_display_formats),
                                       NULL, &priv->connector);
    if (ret) {
        dev_err(&pdev->dev, "failed to init display pipe: %d\n", ret);
        return ret;
    }

    ret = drm_vblank_init(drm, 1);
    if (ret) {
        dev_err(&pdev->dev, "failed to init vblank: %d\n", ret);
        return ret;
    }

    drm_mode_config_reset(drm);

    ret = devm_request_irq(&pdev->dev, priv->irq, quard_display_irq, 0,
                           "quard-display", priv);
    if (ret) {
        dev_err(&pdev->dev, "failed to request irq %d: %d\n", priv->irq, ret);
        return ret;
    }

    ret = drm_dev_register(drm, 0);
    if (ret) {
        dev_err(&pdev->dev, "failed to register drm device: %d\n", ret);
        return ret;
    }

    drm_kms_helper_poll_init(drm);
    drm_fbdev_dma_setup(drm, 32);

    platform_set_drvdata(pdev, drm);

    dev_info(&pdev->dev,
             "Quard-Star display %dx%d registered (id=0x%08x, irq=%d)\n",
             priv->mode.hdisplay, priv->mode.vdisplay,
             readl(priv->base + QUARD_DISP_ID), priv->irq);
    return 0;
}

static int quard_display_remove(struct platform_device *pdev)
{
    struct drm_device *drm = platform_get_drvdata(pdev);

    drm_dev_unregister(drm);
    drm_kms_helper_poll_fini(drm);
    drm_atomic_helper_shutdown(drm);
    return 0;
}

static const struct of_device_id quard_display_of_match[] = {
    { .compatible = "quard,display" },
    { }
};
MODULE_DEVICE_TABLE(of, quard_display_of_match);

static struct platform_driver quard_display_driver = {
    .probe = quard_display_probe,
    .remove = quard_display_remove,
    .driver = {
        .name = "quard-display",
        .of_match_table = quard_display_of_match,
    },
};
module_platform_driver(quard_display_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Wang Xu");
MODULE_DESCRIPTION("Quard-Star DRM/KMS display driver");
```

> 说明：connector 的 kref 由 `drmm_connector_init()` 内部通过 `__drm_mode_object_add()` 初始化，驱动里不需要手动 `refcount_set`。

### 5.3 编译

```sh
cd $PROJECT/drivers/quard_display
make
ls -l quard_display.ko
strings quard_display.ko | grep -m1 vermagic
```

### 5.4 自查

- 生成 `quard_display.ko`；
- vermagic 为 `6.6.164 SMP mod_unload riscv`；
- 无 error / warning。

---

## Task 6: Buildroot 配置（libdrm + modetest）与 rootfs 集成

**Files:**
- Modify: `$BR/.config`
- Create/Update: `$OVERLAY/lib/modules/6.6.164/...`
- Replace: `$PROJECT/output/rootfs.ext4`

### 框架讲解（libdrm/modetest 在用户态的作用）

libdrm 是用户态访问 DRM 设备的库，封装了 `DRM_IOCTL_MODE_*`（`DRM_IOCTL_MODE_GETRESOURCES`、`DRM_IOCTL_MODE_GETCONNECTOR`、`DRM_IOCTL_MODE_CREATE_DUMB`、`DRM_IOCTL_MODE_ADDFB2`、`DRM_IOCTL_MODE_ATOMIC`、`DRM_IOCTL_MODE_DIRTYFB` 等）。`modetest` 是 libdrm 自带测试程序：

- 无参数列出 connectors / CRTCs / planes / framebuffers（`-c -p`）；
- `-s <conn>@<crtc>:<mode>` 设置模式（非 atomic 用 `drmModeSetCrtc`，`-a` 时用 atomic commit）；
- `-a` 启用 atomic API；
- `-v` 配合 `-s` 做 vsync page flip 测试，需要驱动正确送出 `DRM_EVENT_FLIP_COMPLETE` 事件；
- 它会创建 dumb buffer、mmap、写 SMPTE 彩条到 framebuffer，所以也能验证 GEM 与 `FB_BASE` 更新。

### 6.1 打开 Buildroot 配置

```sh
cd $BR
scripts/config --enable LIBDRM
scripts/config --enable LIBDRM_INSTALL_TESTS
make olddefconfig
grep -E '^BR2_PACKAGE_(LIBDRM|LIBDRM_INSTALL_TESTS|LIBPTHREAD_STUBS)=' .config
```

自查：`BR2_PACKAGE_LIBDRM=y`、`BR2_PACKAGE_LIBDRM_INSTALL_TESTS=y`、`BR2_PACKAGE_LIBPTHREAD_STUBS=y`（由 libdrm select 自动打开）。

> libdrm 2.4.120 和 libpthread-stubs 0.5 源码包当前不在 `dl/`，Buildroot 会自动联网下载。如果下载速度慢或失败，可手工放置：`dl/libdrm/libdrm-2.4.120.tar.xz`（校验值见 `package/libdrm/libdrm.hash`）和 `dl/libpthread-stubs/libpthread-stubs-0.5.tar.xz`。

### 6.2 放内核 DRM 模块和外部模块进 overlay

```sh
KERNEL_MOD=$OVERLAY/lib/modules/6.6.164/kernel
EXTRA_MOD=$OVERLAY/lib/modules/6.6.164/extra

mkdir -p $KERNEL_MOD/drivers/gpu/drm $KERNEL_MOD/drivers/video/backlight $KERNEL_MOD/drivers/i2c
mkdir -p $EXTRA_MOD

cp $PROJECT/linux/linux-6.6.164/drivers/gpu/drm/drm.ko \
   $PROJECT/linux/linux-6.6.164/drivers/gpu/drm/drm_kms_helper.ko \
   $PROJECT/linux/linux-6.6.164/drivers/gpu/drm/drm_dma_helper.ko \
   $PROJECT/linux/linux-6.6.164/drivers/gpu/drm/drm_panel_orientation_quirks.ko \
   $KERNEL_MOD/drivers/gpu/drm/

cp $PROJECT/linux/linux-6.6.164/drivers/video/backlight/backlight.ko \
   $KERNEL_MOD/drivers/video/backlight/

# i2c-core.ko 上轮已在 overlay；确认仍在
cp $PROJECT/linux/linux-6.6.164/drivers/i2c/i2c-core.ko \
   $KERNEL_MOD/drivers/i2c/

cp $PROJECT/drivers/quard_display/quard_display.ko $EXTRA_MOD/

find $OVERLAY/lib -type f
```

### 6.3 重建 rootfs 并替换

```sh
cd $BR
make -j$(nproc)
cp output/images/rootfs.ext4 $PROJECT/output/rootfs.ext4
```

自查：

- `make` 成功，`output/target/usr/bin/modetest` 存在（Buildroot 生成的可执行文件）；
- `output/target/usr/lib/libdrm.so`（或 `.so.2`）存在；
- `output/images/rootfs.ext4` 时间戳更新。

### 6.4 启动并加载模块

```sh
cd $PROJECT
./run.sh
```

登录后：

```sh
uname -r
depmod
modprobe i2c_core
modprobe backlight
modprobe drm_panel_orientation_quirks
modprobe drm
modprobe drm_kms_helper
modprobe drm_dma_helper
modprobe quard_display
dmesg | tail -20
```

也可以只执行 `modprobe quard_display`（`modules.dep` 由 `depmod` 生成，依赖会自动拉起）。自查：

- `dmesg` 出现 `Quard-Star display 1920x1080 registered ...`；
- 无 `Unknown symbol`、`invalid module format`、`probe failed`；
- `ls /dev/dri/` 出现 `card0`；
- `ls /dev/fb0` 存在。

---

## Task 7: 全量验证

### 7.1 基本状态

```sh
cat /proc/meminfo | head -1
cat /sys/class/drm/card0-DPI-1/modes
cat /sys/class/drm/card0-DPI-1/status
cat /sys/class/graphics/fb0/virtual_size
```

自查：

- `MemTotal` 约 440–490 MB；
- `modes`：`1920x1080`；
- `status`：`connected`；
- `virtual_size`：`1920,1080`。

### 7.2 modetest 列资源

```sh
modetest -M quard-display
modetest -M quard-display -p
```

自查：1 个 connector（DPI-1）、1 个 CRTC、1 个 primary plane、1 个 encoder。记下 connector ID 和 CRTC ID。

### 7.3 设置模式 + 写屏

```sh
modetest -M quard-display -s <conn_id>@<crtc_id>:1920x1080
```

它会画 SMPTE 彩条并停在等待 stdin（按回车退出）。此时在 host 侧抓图。

host 侧（需在 QEMU 启动时加 QMP，见下）：

```sh
python3 - <<'EOF'
import socket
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect('/tmp/quard-qmp.sock')
f = s.makefile('rwb')
print(f.readline())
f.write(b'{"execute":"qmp_capabilities"}\n'); f.flush(); print(f.readline())
f.write(b'{"execute":"screendump","arguments":{"filename":"/tmp/fb.png","format":"png"}}\n')
f.flush(); print(f.readline())
EOF
file /tmp/fb.png
```

QMP 接入方式：临时把 `run.sh` 的 QEMU 命令加上

```sh
  -qmp unix:/tmp/quard-qmp.sock,server=on,wait=off \
```

（不要和 `-serial mon:stdio` 冲突；这样即可）。

自查：

- `file /tmp/fb.png` 显示 `1920 x 1080`；
- 打开图片能看到 SMPTE 彩条。

### 7.4 page flip / vblank 测试

在 guest 里：

```sh
modetest -M quard-display -s <conn_id>@<crtc_id>:1920x1080 -v
```

它先设模式，然后不断 page flip 并在串口每 60 次翻转打印一次频率。自查：

- 串口周期打印 `freq: 5x.xx Hz`（TCG 软渲染下可能低于 60Hz，但不会卡死、不会超时）；
- 按回车能正常退出；
- `dmesg` 无 oops/警告。

atomic 方式（可选）：

```sh
modetest -M quard-display -a -s <conn_id>@<crtc_id>:1920x1080
```

（`-a` 打开 atomic API，走 `DRM_IOCTL_MODE_ATOMIC`）

### 7.5 fbcon 文本输出

在串口执行：

```sh
dmesg > /dev/tty0
```

然后 QMP 抓图应看到文本渲染到屏幕（fbcon 负责把 `/dev/tty0` 的输出画到 `/dev/fb0`）。

### 7.6 最终确认

自查通过标准（全部满足即验证完成）：

1. `MemTotal` 约 440–490 MB；
2. `modes` 为 `1920x1080`，`status` 为 `connected`，`/dev/fb0` 的 `virtual_size` 为 `1920,1080`；
3. `modetest -M quard-display` 能列出 connector/CRTC/plane/encoder；
4. `modetest -M quard-display -s ... -v` 持续打印 `freq:` 行且无报错；
5. QMP screendump 生成的 PNG 为 1920×1080，内容与 modetest 彩条/色块一致。

---

## 收尾（Task 8，通过后）

- [ ] 更新 `CLAUDE.md`：硬件表加 Display（`0x10007000`，PLIC IRQ 16，1920×1080），DDR 改为 512MB，当前状态加 display，关键决策加一条。
- [ ] 更新 `ROOTFS_UPDATE.md`：内核更新流程补 CMA 配置与 Image 大小核对（可选）。
- [ ] 更新记忆文件 `project-quard-star-from-scratch.md` 和 `MEMORY.md`。
- [ ] 可选：把本次 spec/plan 提交 git。

---

## 风险提示（执行中遇到先看这里）

1. **`modprobe drm` 报 unknown symbol**：检查 `backlight.ko`/`drm_panel_orientation_quirks.ko`/`i2c-core.ko` 是否在 `/lib/modules/6.6.164/kernel/...` 中，`depmod` 是否执行。
2. **`drm_gem_dma_dumb_create` 返回 `-ENOMEM`**：CMA 没开或太小；检查 `.config` 中 `CONFIG_CMA=y`、`CONFIG_DMA_CMA=y`、`CONFIG_CMA_SIZE_MBYTES=64`，以及启动日志 `cma: Reserved ... MiB`。
3. **`/dev/fb0` 不存在**：确认 probe 调用了 `drm_fbdev_dma_setup(drm, 32)` 且在 `drm_dev_register()` 之后。
4. **`modetest -s` 报 `Invalid argument`**：检查 DT 的 `display-timings` 是否完整（`hsync-len`、`hfront-porch` 等必填项）；`mode_valid` 只接受 1920×1080。
5. **screendump 全黑**：确认 `modetest` 在 `-s` 之后保持运行（等待 stdin，不要立刻按回车）；确认 `FB_BASE` 被更新（`devmem 0x1000701c` 或 debugfs）。
6. **中断风暴 / 系统卡死**：ISR 必须 W1C 清 `IRQ_STATUS`（`writel(status, base + QUARD_DISP_IRQ_STATUS)`）后再 `drm_crtc_handle_vblank()`。
7. **modetest 报 `no atomic modesetting support`**：需要 `DRIVER_ATOMIC` 且 core atomic 已启用（`CONFIG_DRM` 已内置支持）。
8. **libdrm 编译卡住/下载失败**：检查网络；或手工把源码包放进 `dl/libdrm/` 和 `dl/libpthread-stubs/`。
9. **Image 超 21MB**：`boot.cmd` 的 `kernel_size=0x1500000`；若 Image 变大超出，需要增大 `kernel_size` 并确保 pflash 槽 `0x400000~0x1900000` 内、DRAM 结束 < `0x82000000`（或者裁剪内核配置）。
