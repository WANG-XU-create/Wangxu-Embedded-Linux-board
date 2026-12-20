# Quard-Star Display 深入实施计划（DPMS/背光 + overlay 多平面 + I2C/EEPROM 内置）

> **执行方式：** 每一步由你手动执行；按 Task 一条消息推进，检查点自行核对，报错贴输出。
> **设计文档：** `docs/superpowers/specs/2026-12-20-display-dpms-backlight-overlay-i2c-intree-design.md`

**目标：** 给 `quard-display` 增加 POWER 寄存器与 overlay plane；Linux 驱动增加 backlight 设备、DPMS 支持和 ARGB8888 overlay plane；把 `quard_i2c`/`quard_eeprom` 迁入内核树内置编译消除 taint。

**架构：**
- QEMU：新增 `POWER`（0x2c）和 `OV_*`（0x30–0x50）寄存器；`gfx_update` 先画主平面再混合 overlay，按 `PANEL_ON` 黑屏、按 `BACKLIGHT` 压暗；
- Linux：`devm_backlight_device_register()` + 标准 connector DPMS（core 映射 CRTC ACTIVE → enable/disable）；overlay plane 用 `drm_universal_plane_init()` + alpha/zpos 属性；
- 内核树：`drivers/i2c/busses/i2c-quard.c`、`drivers/misc/eeprom/quard_eeprom.c` 用 `builtin_platform_driver`/`builtin_i2c_driver`。

**技术栈：** QEMU 8.0.0、Linux 6.6.164、Buildroot 2024.02、modetest、backlight sysfs。

---

## 约定

```sh
PROJECT=/home/wang/Wangxu-Embedded-Linux-board
CROSS=/opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu
BR=$PROJECT/buildroot-2024.02
OVERLAY=$BR/board/quard-star/rootfs-overlay
KERNEL=$PROJECT/linux/linux-6.6.164
```

---

## Task 1: QEMU 控制器扩展（POWER + overlay）

**Files:**
- Modify: `qemu-8.0.0/hw/display/quard_display.c`

### 框架讲解

QEMU 显示模型把“像素合成”全放在 `gfx_update` 里：主平面用 `framebuffer_update_display` 读 guest 物理内存；overlay 需要额外读一块 guest 物理内存并按 alpha 混合到 `DisplaySurface`。`address_space_read()` 可以在不映射整段内存的情况下按行读取物理地址。`POWER` 寄存器把面板开关与背光亮度合并为一个寄存器，`PANEL_ON=0` 时直接黑屏（screendump 可验证），`BACKLIGHT` 在写入像素时做 RGB 缩放。

### 1.1 新增寄存器定义与状态字段

在 `quard_display.c` 的寄存器宏之后追加：

```c
#define QUARD_DISP_POWER        0x2c    /* bit0 PANEL_ON; bit[23:16] BACKLIGHT 0..100 */
#define QUARD_DISP_OV_BASE      0x30    /* overlay 帧缓冲物理基址 */
#define QUARD_DISP_OV_WIDTH     0x34    /* overlay 宽度 */
#define QUARD_DISP_OV_HEIGHT    0x38    /* overlay 高度 */
#define QUARD_DISP_OV_STRIDE    0x3c    /* overlay 行字节数 */
#define QUARD_DISP_OV_FORMAT    0x40    /* 0=ARGB8888, 1=XRGB8888, 2=RGB565 */
#define QUARD_DISP_OV_POS_X     0x44    /* overlay 左上角 X */
#define QUARD_DISP_OV_POS_Y     0x48    /* overlay 左上角 Y */
#define QUARD_DISP_OV_ALPHA     0x4c    /* 全局 alpha 0..0xffff */
#define QUARD_DISP_OV_CTRL      0x50    /* bit0 ENABLE */

#define QUARD_DISP_POWER_PANEL_ON   BIT(0)
#define QUARD_DISP_OV_CTRL_ENABLE   BIT(0)

/* overlay 的 OV_FORMAT 编码（与主平面 FORMAT 编码不同，不要混用） */
#define QUARD_DISP_OV_FMT_ARGB8888 0
#define QUARD_DISP_OV_FMT_XRGB8888 1
#define QUARD_DISP_OV_FMT_RGB565   2
```

> 注意：主平面 `FORMAT` 仍是 0=XRGB8888、1=RGB565，与 overlay 的 `OV_FORMAT` 编码不同，不要混用宏。

在 `struct QuardDisplayState` 末尾追加：

```c
    uint32_t power;
    uint32_t ov_base;
    uint32_t ov_width;
    uint32_t ov_height;
    uint32_t ov_stride;
    uint32_t ov_format;
    uint32_t ov_pos_x;
    uint32_t ov_pos_y;
    uint32_t ov_alpha;
    uint32_t ov_ctrl;
```

### 1.2 读/写/复位

`quard_display_read()` 增加：

```c
    case QUARD_DISP_POWER:
        return s->power;
    case QUARD_DISP_OV_BASE:
        return s->ov_base;
    case QUARD_DISP_OV_WIDTH:
        return s->ov_width;
    case QUARD_DISP_OV_HEIGHT:
        return s->ov_height;
    case QUARD_DISP_OV_STRIDE:
        return s->ov_stride;
    case QUARD_DISP_OV_FORMAT:
        return s->ov_format;
    case QUARD_DISP_OV_POS_X:
        return s->ov_pos_x;
    case QUARD_DISP_OV_POS_Y:
        return s->ov_pos_y;
    case QUARD_DISP_OV_ALPHA:
        return s->ov_alpha;
    case QUARD_DISP_OV_CTRL:
        return s->ov_ctrl;
```

`quard_display_write()` 增加：

```c
    case QUARD_DISP_POWER: {
        uint32_t bl = (value >> 16) & 0xff;

        if (bl > 100)
            bl = 100;
        s->power = (value & QUARD_DISP_POWER_PANEL_ON) | (bl << 16);
        s->invalidate = true;
        break;
    }
    case QUARD_DISP_OV_BASE:
        s->ov_base = value;
        s->invalidate = true;
        break;
    case QUARD_DISP_OV_WIDTH:
        if (value <= QUARD_DISP_MAX_DIM) {
            s->ov_width = value;
            s->invalidate = true;
        }
        break;
    case QUARD_DISP_OV_HEIGHT:
        if (value <= QUARD_DISP_MAX_DIM) {
            s->ov_height = value;
            s->invalidate = true;
        }
        break;
    case QUARD_DISP_OV_STRIDE:
        s->ov_stride = value;
        s->invalidate = true;
        break;
    case QUARD_DISP_OV_FORMAT:
        s->ov_format = value;
        s->invalidate = true;
        break;
    case QUARD_DISP_OV_POS_X:
        s->ov_pos_x = value;
        s->invalidate = true;
        break;
    case QUARD_DISP_OV_POS_Y:
        s->ov_pos_y = value;
        s->invalidate = true;
        break;
    case QUARD_DISP_OV_ALPHA:
        s->ov_alpha = value & 0xffff;
        s->invalidate = true;
        break;
    case QUARD_DISP_OV_CTRL:
        s->ov_ctrl = value & QUARD_DISP_OV_CTRL_ENABLE;
        s->invalidate = true;
        break;
```

`quard_display_reset()` 追加：

```c
    s->power = 100u << 16;
    s->ov_base = 0;
    s->ov_width = 0;
    s->ov_height = 0;
    s->ov_stride = 0;
    s->ov_format = 0;
    s->ov_pos_x = 0;
    s->ov_pos_y = 0;
    s->ov_alpha = 0xffff;
    s->ov_ctrl = 0;
```

并在 `quard_display_realize()` 中初始化默认值：

```c
    s->power = 100u << 16;
    s->ov_alpha = 0xffff;
```

### 1.3 overlay 合法性与绘制

新增辅助函数：

```c
static bool quard_overlay_valid(const QuardDisplayState *s)
{
    uint32_t bpp;

    if (!(s->ov_ctrl & QUARD_DISP_OV_CTRL_ENABLE))
        return false;
    if (s->ov_width == 0 || s->ov_height == 0)
        return false;
    if (s->ov_width > QUARD_DISP_MAX_DIM || s->ov_height > QUARD_DISP_MAX_DIM)
        return false;
    if (s->ov_base == 0)
        return false;
    switch (s->ov_format) {
    case QUARD_DISP_OV_FMT_ARGB8888:
    case QUARD_DISP_OV_FMT_XRGB8888:
        bpp = 4;
        break;
    case QUARD_DISP_OV_FMT_RGB565:
        bpp = 2;
        break;
    default:
        return false;
    }
    return s->ov_stride >= s->ov_width * bpp;
}

/* 从 guest 物理内存读一行 overlay 像素并混合到 surface 的 dest 行 */
static void quard_overlay_blend_row(QuardDisplayState *s, uint8_t *dst,
                                    const uint8_t *src, int width, int bright)
{
    int x;

    for (x = 0; x < width; x++) {
        uint32_t fg, a, bg, out;
        uint8_t r, g, b;
        int px_a;

        switch (s->ov_format) {
        case QUARD_DISP_OV_FMT_ARGB8888: {
            uint32_t px = ldl_le_p(src + x * 4);
            px_a = (px >> 24) & 0xff;
            r = (px >> 16) & 0xff;
            g = (px >> 8) & 0xff;
            b = px & 0xff;
            break;
        }
        case QUARD_DISP_OV_FMT_XRGB8888: {
            uint32_t px = ldl_le_p(src + x * 4);
            px_a = 0xff;
            r = (px >> 16) & 0xff;
            g = (px >> 8) & 0xff;
            b = px & 0xff;
            break;
        }
        default: { /* RGB565 */
            uint16_t px = lduw_le_p(src + x * 2);
            px_a = 0xff;
            r = ((px >> 11) & 0x1f) << 3;
            g = ((px >> 5) & 0x3f) << 2;
            b = (px & 0x1f) << 3;
            break;
        }
        }

        if (bright < 100) {
            r = (r * bright) / 100;
            g = (g * bright) / 100;
            b = (b * bright) / 100;
        }

        fg = rgb_to_pixel32(r, g, b);
        bg = ((uint32_t *)dst)[x];
        a = (uint32_t)px_a * s->ov_alpha / 0xffff;   /* 有效 alpha 0..255 */
        out = 0;
        out |= ((fg & 0xff) * a + (bg & 0xff) * (255 - a)) / 255;
        out |= ((((fg >> 8) & 0xff) * a + ((bg >> 8) & 0xff) * (255 - a)) / 255) << 8;
        out |= ((((fg >> 16) & 0xff) * a + ((bg >> 16) & 0xff) * (255 - a)) / 255) << 16;
        ((uint32_t *)dst)[x] = out;
    }
}

/* 把 overlay 帧缓冲混合到 surface 上（裁剪到屏幕内） */
static void quard_display_blend_overlay(QuardDisplayState *s,
                                        DisplaySurface *surface)
{
    SysBusDevice *sbd = SYS_BUS_DEVICE(s);
    uint8_t *data = surface_data(surface);
    int stride = surface_stride(surface);
    int bpp = (s->ov_format == QUARD_DISP_OV_FMT_RGB565) ? 2 : 4;
    int bright = (s->power >> 16) & 0xff;
    int x0, y0, x1, y1, y;
    uint8_t *rowbuf;

    if (!quard_overlay_valid(s))
        return;

    x0 = s->ov_pos_x;
    y0 = s->ov_pos_y;
    x1 = x0 + s->ov_width;
    y1 = y0 + s->ov_height;
    /* 裁剪到屏幕 [0,width) x [0,height) */
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)s->width) x1 = s->width;
    if (y1 > (int)s->height) y1 = s->height;
    if (x1 <= x0 || y1 <= y0)
        return;

    rowbuf = g_malloc((x1 - x0) * bpp);
    for (y = y0; y < y1; y++) {
        hwaddr src = (hwaddr)s->ov_base +
                     (hwaddr)(y - s->ov_pos_y) * s->ov_stride +
                     (hwaddr)(x0 - s->ov_pos_x) * bpp;
        uint8_t *dst = data + (size_t)y * stride + (size_t)x0 * 4;

        address_space_read(sysbus_address_space(sbd), src,
                           MEMTXATTRS_UNSPECIFIED, rowbuf, (x1 - x0) * bpp);
        quard_overlay_blend_row(s, dst, rowbuf, x1 - x0, bright);
    }
    g_free(rowbuf);
}
```

> 需要 `#include "exec/memory.h"`（已有，经 hw/sysbus.h 间接包含，若编译报 `MEMTXATTRS_UNSPECIFIED` 未定义则显式加 `#include "exec/memattrs.h"`）。

修改 `quard_display_update()`：把整个函数替换为下面版本（保留原有主平面绘制，增加面板关闭、背光压暗、overlay 混合）：

```c
static void quard_display_update(void *opaque)
{
    QuardDisplayState *s = opaque;
    SysBusDevice *sbd = SYS_BUS_DEVICE(s);
    DisplaySurface *surface;
    drawfn fn;
    int first = 0, last = 0;
    int bright;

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

    /* 面板关闭：不读帧缓冲，直接整屏黑 */
    if (!(s->power & QUARD_DISP_POWER_PANEL_ON)) {
        memset(surface_data(surface), 0,
               (size_t)surface_stride(surface) * s->height);
        dpy_gfx_update(s->con, 0, 0, s->width, s->height);
        s->invalidate = false;
        return;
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

    /* 背光亮度压暗主平面（brightness<100 时整屏缩放 RGB） */
    bright = (s->power >> 16) & 0xff;
    if (bright < 100) {
        uint8_t *d = surface_data(surface);
        int stride = surface_stride(surface);
        int y, x;

        for (y = 0; y < (int)s->height; y++) {
            uint32_t *row = (uint32_t *)(d + (size_t)y * stride);
            for (x = 0; x < (int)s->width; x++) {
                uint32_t px = row[x];
                uint32_t r = ((px >> 16) & 0xff) * bright / 100;
                uint32_t g = ((px >> 8) & 0xff) * bright / 100;
                uint32_t b = (px & 0xff) * bright / 100;
                row[x] = (r << 16) | (g << 8) | b;
            }
        }
        s->invalidate = true;
    }

    /* 叠加 overlay（有 overlay 时整屏重绘，避免脏位只覆盖主平面区域） */
    if (quard_overlay_valid(s)) {
        quard_display_blend_overlay(s, surface);
        dpy_gfx_update(s->con, 0, 0, s->width, s->height);
        s->invalidate = false;
        return;
    }

    if (first >= 0) {
        dpy_gfx_update(s->con, 0, first, s->width, last - first + 1);
    }
    s->invalidate = false;
}
```

> 说明：`quard_overlay_blend_row()` 中 `rgb_to_pixel32(r,g,b)` 返回 `(r<<16)|(g<<8)|b`，与 `DisplaySurface` 的 `PIXMAN_x8r8g8b8` 字节序一致（小端 0x00RRGGBB），直接按 32 位读写即可。`QUARD_DISP_OV_FMT_RGB565` 分支保留支持但 Linux 驱动只暴露 ARGB8888/XRGB8888。

### 1.4 编译与自查

```sh
cd $PROJECT/qemu-8.0.0/build
ninja -j$(nproc) && ninja install
strings $PROJECT/output/qemu/bin/qemu-system-riscv64 | grep -m1 '^quard-display$'
```

自查：编译通过，无 error。

---

## Task 2: Linux 驱动 — POWER / backlight / DPMS

**Files:**
- Modify: `$KERNEL/drivers/gpu/drm/quard/quard_display.c`
- Modify: `$KERNEL/drivers/gpu/drm/quard/Kconfig`

### 框架讲解

- **backlight 子系统**：驱动实现 `struct backlight_ops.update_status()` 并通过 `devm_backlight_device_register()` 注册一个 `backlight_device`；用户态写 `/sys/class/backlight/<name>/brightness` 时 core 调用 `update_status`。`backlight_get_brightness()` 会考虑 `bl_power`/blank 状态。
- **DPMS**：atomic 驱动不需要 `.dpms` 回调。DRM core 把 connector 的 `DPMS` 属性（`DRM_IOCTL_MODE_OBJ_SETPROPERTY`，或 `modetest -w <conn>:DPMS:<val>`）转成 CRTC `ACTIVE` 的原子提交，进而调用 `pipe->enable()/disable()`；fbdev blank（`fb_blank`）经 `drm_fb_helper_blank` → `drm_client_modeset_dpms` 同样走 `ACTIVE`。所以只要在 `enable()`/`disable()` 里联动 `POWER.PANEL_ON` 即可。

### 2.1 Kconfig 增加 `select BACKLIGHT_CLASS_DEVICE`

`$KERNEL/drivers/gpu/drm/quard/Kconfig`：

```text
# SPDX-License-Identifier: GPL-2.0-only
config DRM_QUARD
	bool "Quard-Star display controller"
	depends on DRM=y
	depends on OF
	select DRM_KMS_HELPER
	select DRM_GEM_DMA_HELPER
	select VIDEOMODE_HELPERS
	select BACKLIGHT_CLASS_DEVICE
	help
	  DRM/KMS driver for the Quard-Star QEMU board display controller.
	  Supports multiple display-timings read from device tree,
	  overlay plane with alpha blending and backlight control.
```

### 2.2 驱动代码修改

在 `quard_display.c` 顶部 include 增加：

```c
#include <linux/backlight.h>
#include <drm/drm_blend.h>
#include <drm/drm_plane.h>
#include <drm/drm_rect.h>
```

寄存器宏增加：

```c
#define QUARD_DISP_POWER        0x2c    /* bit0 PANEL_ON; bit[23:16] BACKLIGHT 0..100 */
#define QUARD_DISP_OV_BASE      0x30
#define QUARD_DISP_OV_WIDTH     0x34
#define QUARD_DISP_OV_HEIGHT    0x38
#define QUARD_DISP_OV_STRIDE    0x3c
#define QUARD_DISP_OV_FORMAT    0x40
#define QUARD_DISP_OV_POS_X     0x44
#define QUARD_DISP_OV_POS_Y     0x48
#define QUARD_DISP_OV_ALPHA     0x4c
#define QUARD_DISP_OV_CTRL      0x50

#define QUARD_DISP_POWER_PANEL_ON   BIT(0)
#define QUARD_DISP_OV_CTRL_ENABLE   BIT(0)
#define QUARD_DISP_OV_FMT_ARGB8888  0
#define QUARD_DISP_OV_FMT_XRGB8888  1
```

`struct quard_display` 增加：

```c
    struct backlight_device *bl;        /* backlight 子系统设备 */
    int brightness;                     /* 当前背光亮度 0..100 */
    struct drm_plane overlay;           /* overlay plane */
```

新增 backlight 回调与 ops（放在 `quard_display_formats` 之后）：

```c
/*
 * quard_bl_update_status: backlight core 在亮度/电源变化时调用。
 * 把亮度写入控制器 POWER 寄存器（面板使能时 PANEL_ON=1）。
 */
static int quard_bl_update_status(struct backlight_device *bd)
{
    struct quard_display *priv = bl_get_data(bd);
    int bright = backlight_get_brightness(bd);
    u32 val = 0;

    priv->brightness = bright;
    if (priv->enabled)
        val = QUARD_DISP_POWER_PANEL_ON | ((u32)bright << 16);
    writel(val, priv->base + QUARD_DISP_POWER);
    return 0;
}

static const struct backlight_ops quard_bl_ops = {
    .options = BL_CORE_SUSPENDRESUME,
    .update_status = quard_bl_update_status,
};
```

`quard_display_enable()` 末尾、`drm_crtc_vblank_on()` 之前加：

```c
    /* 面板上电并恢复背光亮度 */
    writel(QUARD_DISP_POWER_PANEL_ON | ((u32)priv->brightness << 16),
           priv->base + QUARD_DISP_POWER);
```

`quard_display_disable()` 中 `writel(0, ...QUARD_DISP_IRQ_ENABLE)` 之后加：

```c
    writel(0, priv->base + QUARD_DISP_POWER);      /* 面板下电、背光关 */
```

`quard_display_probe()` 在 `drm_fbdev_dma_setup(drm, 32);` 之前注册 backlight：

```c
    {
        struct backlight_properties props = {
            .type = BACKLIGHT_RAW,
            .max_brightness = 100,
            .brightness = 100,
        };

        priv->brightness = 100;
        priv->bl = devm_backlight_device_register(&pdev->dev, "quard-display",
                    &pdev->dev, priv, &quard_bl_ops, &props);
        if (IS_ERR(priv->bl)) {
            dev_warn(&pdev->dev, "failed to register backlight: %ld\n",
                     PTR_ERR(priv->bl));
            priv->bl = NULL;
        }
    }
```

### 2.3 编译（先不配 DRM_QUARD 新选项，仅验证编译）

Task 4 才改 `.config`；这里可以先单独编译验证：

```sh
cd $KERNEL
make ARCH=riscv CROSS_COMPILE=${CROSS}- -j$(nproc) drivers/gpu/drm/quard/quard_display.o
```

自查：无 error（若报 `BACKLIGHT_CLASS_DEVICE` 未定义相关，先检查 include）。

---

## Task 3: Linux 驱动 — overlay plane（ARGB8888 + alpha）

**Files:**
- Modify: `$KERNEL/drivers/gpu/drm/quard/quard_display.c`

### 框架讲解

`drm_universal_plane_init()` 是创建通用 plane 的低层 API：传入 `possible_crtcs` 掩码（`drm_crtc_mask(&pipe->crtc)` 表示只能挂到我们的 CRTC）、格式数组、`DRM_PLANE_TYPE_OVERLAY`。`drm_plane_helper_add()` 挂 `drm_plane_helper_funcs`（`atomic_check`/`atomic_update`/`atomic_disable`）。`drm_plane_create_alpha_property()` 暴露 `alpha` 属性（0..0xffff）；`drm_plane_create_zpos_immutable_property()` 暴露不可变 `zpos`（要求所有 plane 都有 zpos，所以 primary 也要设 0）。`drm_mode_config_cleanup()` 会调用 `plane->funcs->destroy`，因此 `quard_overlay_plane_funcs.destroy = drm_plane_cleanup`。

### 3.1 新增 overlay 格式、回调与 helper

在 `quard_display_formats` 之后增加：

```c
static const u32 quard_overlay_formats[] = {
    DRM_FORMAT_ARGB8888,
    DRM_FORMAT_XRGB8888,
};

static const struct drm_plane_funcs quard_overlay_plane_funcs = {
    .update_plane = drm_atomic_helper_update_plane,
    .disable_plane = drm_atomic_helper_disable_plane,
    .destroy = drm_plane_cleanup,
    .reset = drm_atomic_helper_plane_reset,
    .atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
    .atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

static int quard_overlay_atomic_check(struct drm_plane *plane,
                                      struct drm_atomic_state *state)
{
    struct drm_plane_state *new_state = drm_atomic_get_new_plane_state(state, plane);
    struct drm_crtc_state *crtc_state;

    if (!new_state->fb || !new_state->crtc)
        return 0;

    crtc_state = drm_atomic_get_new_crtc_state(state, new_state->crtc);
    if (IS_ERR(crtc_state))
        return PTR_ERR(crtc_state);

    /* 不允许缩放；允许定位（裁剪到屏幕内） */
    return drm_atomic_helper_check_plane_state(new_state, crtc_state,
                                               DRM_PLANE_NO_SCALING,
                                               DRM_PLANE_NO_SCALING,
                                               true, true);
}

static void quard_overlay_atomic_update(struct drm_plane *plane,
                                        struct drm_atomic_state *state)
{
    struct drm_plane_state *new_state = drm_atomic_get_new_plane_state(state, plane);
    struct drm_framebuffer *fb = new_state->fb;
    struct quard_display *priv = container_of(plane, struct quard_display, overlay);
    dma_addr_t addr;
    u32 fmt;

    if (!fb)
        return;

    addr = drm_fb_dma_get_gem_addr(fb, new_state, 0);
    if (fb->format->format == DRM_FORMAT_ARGB8888)
        fmt = QUARD_DISP_OV_FMT_ARGB8888;
    else
        fmt = QUARD_DISP_OV_FMT_XRGB8888;

    writel(lower_32_bits(addr), priv->base + QUARD_DISP_OV_BASE);
    writel(drm_rect_width(&new_state->dst), priv->base + QUARD_DISP_OV_WIDTH);
    writel(drm_rect_height(&new_state->dst), priv->base + QUARD_DISP_OV_HEIGHT);
    writel(fb->pitches[0], priv->base + QUARD_DISP_OV_STRIDE);
    writel(fmt, priv->base + QUARD_DISP_OV_FORMAT);
    writel(new_state->dst.x1, priv->base + QUARD_DISP_OV_POS_X);
    writel(new_state->dst.y1, priv->base + QUARD_DISP_OV_POS_Y);
    writel(new_state->alpha, priv->base + QUARD_DISP_OV_ALPHA);
    writel(QUARD_DISP_OV_CTRL_ENABLE, priv->base + QUARD_DISP_OV_CTRL);
}

static void quard_overlay_atomic_disable(struct drm_plane *plane,
                                         struct drm_atomic_state *state)
{
    struct quard_display *priv = container_of(plane, struct quard_display, overlay);

    writel(0, priv->base + QUARD_DISP_OV_CTRL);
}

static const struct drm_plane_helper_funcs quard_overlay_helper_funcs = {
    .atomic_check = quard_overlay_atomic_check,
    .atomic_update = quard_overlay_atomic_update,
    .atomic_disable = quard_overlay_atomic_disable,
};
```

### 3.2 probe 中初始化 overlay plane

在 `drm_simple_display_pipe_init()` 成功后、`drm_vblank_init()` 之前插入：

```c
    /* 初始化 overlay plane：挂到同一个 CRTC，支持 ARGB8888/XRGB8888 */
    ret = drm_universal_plane_init(drm, &priv->overlay,
                                   drm_crtc_mask(&priv->pipe.crtc),
                                   &quard_overlay_plane_funcs,
                                   quard_overlay_formats,
                                   ARRAY_SIZE(quard_overlay_formats),
                                   NULL, DRM_PLANE_TYPE_OVERLAY, "overlay");
    if (ret) {
        dev_err(&pdev->dev, "failed to init overlay plane: %d\n", ret);
        return ret;
    }
    drm_plane_helper_add(&priv->overlay, &quard_overlay_helper_funcs);
    /* 暴露 alpha 属性（0..0xffff）与不可变 zpos（primary=0, overlay=1） */
    drm_plane_create_alpha_property(&priv->overlay);
    drm_plane_create_zpos_immutable_property(&priv->overlay, 1);
    drm_plane_create_zpos_immutable_property(&priv->pipe.plane, 0);
```

### 3.3 编译

```sh
cd $KERNEL
make ARCH=riscv CROSS_COMPILE=${CROSS}- -j$(nproc) drivers/gpu/drm/quard/quard_display.o
```

自查：无 error / warning（若有 `drm_universal_plane_init` implicit，检查 include `<drm/drm_plane.h>`）。

---

## Task 4: `quard_i2c` / `quard_eeprom` 迁入内核树

**Files:**
- Create: `$KERNEL/drivers/i2c/busses/i2c-quard.c`
- Modify: `$KERNEL/drivers/i2c/busses/Kconfig`
- Modify: `$KERNEL/drivers/i2c/busses/Makefile`
- Create: `$KERNEL/drivers/misc/eeprom/quard_eeprom.c`
- Modify: `$KERNEL/drivers/misc/eeprom/Kconfig`
- Modify: `$KERNEL/drivers/misc/eeprom/Makefile`
- Delete: `$PROJECT/drivers/quard_i2c/`、`$PROJECT/drivers/quard_eeprom/`

### 框架讲解

`builtin_platform_driver()` / `builtin_i2c_driver()` 是内置驱动的注册宏，展开为 `device_initcall`，启动时自动 `platform_driver_register` / `i2c_add_driver`，无需 `modprobe`，也就没有 out-of-tree taint。I2C adapter 的 `probe` 流程不变（`i2c_add_adapter()` 扫描 DT 子节点创建 `i2c_client`）；EEPROM client 驱动用 `i2c_smbus_read/write_byte_data` 读写，sysfs `eeprom` 属性路径不变。

### 4.1 复制并改写 `i2c-quard.c`

```sh
cp $PROJECT/drivers/quard_i2c/quard_i2c.c $KERNEL/drivers/i2c/busses/i2c-quard.c
```

修改：

1. 文件头注释补充中文说明；
2. 将末尾：

```c
static struct platform_driver quard_i2c_driver = {
    .probe = quard_i2c_probe,
    .remove = quard_i2c_remove,
    .driver = {
        .name = "quard-i2c",
        .of_match_table = quard_i2c_of_match,
    },
};
module_platform_driver(quard_i2c_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Wang Xu");
MODULE_DESCRIPTION("Quard-Star I2C adapter driver");
```

改为：

```c
/*
 * 平台驱动：匹配 platform bus 上的 "quard,i2c" 设备节点。
 * 内置驱动使用 builtin_platform_driver()，启动时自动注册。
 */
static struct platform_driver quard_i2c_driver = {
    .probe = quard_i2c_probe,
    .remove = quard_i2c_remove,
    .driver = {
        .name = "quard-i2c",
        .of_match_table = quard_i2c_of_match,
    },
};
builtin_platform_driver(quard_i2c_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Wang Xu");
MODULE_DESCRIPTION("Quard-Star I2C adapter driver");
```

3. `#include <linux/module.h>` 保留（`MODULE_DEVICE_TABLE`/`MODULE_LICENSE` 需要）。

### 4.2 复制并改写 `quard_eeprom.c`

```sh
cp $PROJECT/drivers/quard_eeprom/quard_eeprom.c $KERNEL/drivers/misc/eeprom/quard_eeprom.c
```

修改末尾：

```c
module_i2c_driver(quard_eeprom_driver);
```

改为：

```c
builtin_i2c_driver(quard_eeprom_driver);
```

并在文件头补充中文注释。

### 4.3 Kconfig / Makefile 挂接

`$KERNEL/drivers/i2c/busses/Kconfig` 在 `endmenu` 之前追加：

```text
config I2C_QUARD
	bool "Quard-Star I2C controller"
	depends on OF
	help
	  I2C master controller for the Quard-Star QEMU board.
	  Supports master_xfer and SMBus transfers.
```

`$KERNEL/drivers/i2c/busses/Makefile` 在 `obj-$(CONFIG_I2C_VIRTIO) += i2c-virtio.o` 之后追加：

```makefile
obj-$(CONFIG_I2C_QUARD)		+= i2c-quard.o
```

`$KERNEL/drivers/misc/eeprom/Kconfig` 在 `endmenu` 之前追加：

```text
config EEPROM_QUARD
	bool "Quard-Star 24C02 EEPROM client"
	depends on I2C && SYSFS
	help
	  I2C client driver for the Quard-Star 24C02 EEPROM (256 bytes,
	  sysfs eeprom attribute).
```

`$KERNEL/drivers/misc/eeprom/Makefile` 末尾追加：

```makefile
obj-$(CONFIG_EEPROM_QUARD)	+= quard_eeprom.o
```

### 4.4 删除旧外部模块目录

```sh
rm -rf $PROJECT/drivers/quard_i2c $PROJECT/drivers/quard_eeprom
ls $PROJECT/drivers/
```

### 4.5 自查

```sh
ls -l $KERNEL/drivers/i2c/busses/i2c-quard.c $KERNEL/drivers/misc/eeprom/quard_eeprom.c
grep -n "QUARD" $KERNEL/drivers/i2c/busses/Kconfig $KERNEL/drivers/i2c/busses/Makefile \
               $KERNEL/drivers/misc/eeprom/Kconfig $KERNEL/drivers/misc/eeprom/Makefile
```

预期：两文件存在，4 个 Kconfig/Makefile 各有 `QUARD` 条目。

---

## Task 5: 内核配置、编译、rootfs 清理与写入 pflash

**Files:**
- Modify: `$KERNEL/.config`
- Build: `$KERNEL/arch/riscv/boot/Image`、`modules`
- Modify: `output/lowlevelboot/fw_uboot.bin`
- Modify: `$OVERLAY/etc/init.d/S99quard-modules`、删除 overlay 旧模块
- Replace: `output/rootfs.ext4`

### 5.1 内核配置

```sh
cd $KERNEL

# 打开新增的内置驱动（I2C adapter 与 EEPROM client）
./scripts/config --enable I2C_QUARD
./scripts/config --enable EEPROM_QUARD
# DRM_QUARD 已 y；Kconfig 已加 select BACKLIGHT_CLASS_DEVICE，重新对齐依赖
make ARCH=riscv CROSS_COMPILE=${CROSS}- olddefconfig

# 检查
grep -E '^CONFIG_(DRM|DRM_QUARD|BACKLIGHT_CLASS_DEVICE|I2C|I2C_QUARD|I2C_CHARDEV|EEPROM_QUARD|CMA|DMA_CMA|CMA_SIZE_MBYTES)=' .config
```

自查：

- `CONFIG_DRM=y`、`CONFIG_DRM_QUARD=y`、`CONFIG_BACKLIGHT_CLASS_DEVICE=y`
- `CONFIG_I2C=y`、`CONFIG_I2C_QUARD=y`、`CONFIG_I2C_CHARDEV=m`、`CONFIG_EEPROM_QUARD=y`
- `CONFIG_CMA=y`、`CONFIG_DMA_CMA=y`、`CONFIG_CMA_SIZE_MBYTES=64`

### 5.2 编译 Image 与 modules

```sh
cd $KERNEL
make ARCH=riscv CROSS_COMPILE=${CROSS}- -j$(nproc) Image
make ARCH=riscv CROSS_COMPILE=${CROSS}- -j$(nproc) modules
```

自查：

```sh
grep -iE "quard_display|quard_i2c|quard_eeprom" System.map | head
ls drivers/video/backlight/backlight.ko drivers/i2c/i2c-core.ko 2>&1
```

- `System.map` 出现三组符号；
- `backlight.ko`、`i2c-core.ko` 应不存在（已内置）；旧的残留文件可删除：`rm -f drivers/video/backlight/backlight.ko drivers/i2c/i2c-core.ko`。

### 5.3 核对 Image 大小并写入 pflash

```sh
stat -c '%s %n' arch/riscv/boot/Image
od -An -tx8 -j 8 -N 16 arch/riscv/boot/Image
```

自查：大小 < `22020096`；`0x80200000 + image_size < 0x82000000`。

```sh
dd if=$KERNEL/arch/riscv/boot/Image \
   of=$PROJECT/output/lowlevelboot/fw_uboot.bin \
   conv=notrunc bs=1k seek=4096 status=none
```

### 5.4 清理 overlay 与 S99 脚本

```sh
rm -f $OVERLAY/lib/modules/6.6.164/extra/quard_i2c.ko \
      $OVERLAY/lib/modules/6.6.164/extra/quard_eeprom.ko \
      $OVERLAY/lib/modules/6.6.164/kernel/drivers/video/backlight/backlight.ko
rmdir $OVERLAY/lib/modules/6.6.164/kernel/drivers/video/backlight 2>/dev/null
rmdir $OVERLAY/lib/modules/6.6.164/kernel/drivers/video 2>/dev/null

find $OVERLAY/lib -type f | sort
```

预期只剩 `i2c-dev.ko`。

修改 `$OVERLAY/etc/init.d/S99quard-modules` 为：

```sh
#!/bin/sh
# 开机自动加载 Quard-Star 仍为模块的驱动（仅 i2c-dev）
# quard_display、quard_i2c、quard_eeprom、drm、i2c-core、backlight 已内置进内核

case "$1" in
    start)
        echo "Loading Quard-Star modules..."
        /sbin/depmod
        /sbin/modprobe i2c_dev
        ;;
    stop)
        /sbin/rmmod i2c_dev 2>/dev/null
        ;;
    restart|reload)
        "$0" stop
        "$0" start
        ;;
    *)
        echo "Usage: $0 {start|stop|restart}"
        exit 1
        ;;
esac
exit 0
```

```sh
chmod +x $OVERLAY/etc/init.d/S99quard-modules
```

### 5.5 重建 rootfs 并替换

```sh
rm -rf $BR/output/target/lib/modules

cd $BR
make -j$(nproc)

find output/target/lib/modules/6.6.164 -type f | sort
ls -l output/target/usr/bin/modetest

cp output/images/rootfs.ext4 $PROJECT/output/rootfs.ext4
```

自查：target 下只有 `i2c-dev.ko`；`modetest` 存在；`rootfs.ext4` 已替换。

> 如果 `quard_scratch`/`quard_gpio` 仍需在 `/root` 下加载，它们不在 `/lib/modules` 下，不受影响；本次配置变更没有改动 `struct device` 布局（`BACKLIGHT_CLASS_DEVICE` 从 m 到 y 不改变结构体），但为保险建议顺手重编：`cd drivers/quard_scratch && make clean && make`、`cd drivers/quard_gpio && make clean && make`，并更新 overlay `/root/*.ko`。

---

## Task 6: 启动与验证

### 6.1 启动并检查内置驱动

```sh
cd $PROJECT
rm -f /tmp/quard-qmp.sock
./run.sh
```

登录后：

```sh
dmesg | grep -iE 'quard|i2c|drm|backlight' | tail -30
lsmod
ls /sys/class/backlight/
ls /dev/dri/ /dev/fb0 /dev/i2c-0
```

自查：

- `dmesg` 出现 `Quard-Star display registered: 5 modes ...`、`Quard-Star I2C adapter registered`，无 oops；
- `lsmod` 只有 `i2c_dev`（无 quard_*、drm、i2c_core、backlight）；
- `/sys/class/backlight/quard-display` 存在；
- `/dev/i2c-0`、`/dev/dri/card0`、`/dev/fb0` 存在。

### 6.2 backlight 验证

```sh
cat /sys/class/backlight/quard-display/brightness
cat /sys/class/backlight/quard-display/max_brightness

echo 50 > /sys/class/backlight/quard-display/brightness
cat /sys/class/backlight/quard-display/brightness
```

停住时按 `Ctrl-a c` 切到 `(qemu)` 执行 `screendump /tmp/fb_bl50.png -f png`，再切回 guest：

```sh
echo 100 > /sys/class/backlight/quard-display/brightness
```

host 侧 `file /tmp/fb_bl50.png` 确认尺寸，并用图片查看器对比 50 与 100 的亮度差异（50 时画面明显变暗）。

### 6.3 DPMS 验证

```sh
# 查看 connector id 与 DPMS 属性
modetest -M quard-display -c

# DPMS Off（3）：画面黑屏
modetest -M quard-display -w <conn_id>:DPMS:3
# 切 monitor 抓图 /tmp/fb_dpms_off.png，应为全黑

# DPMS On（0）：恢复
modetest -M quard-display -w <conn_id>:DPMS:0
# 抓图 /tmp/fb_dpms_on.png，应恢复画面
```

自查：`fb_dpms_off.png` 全黑；`fb_dpms_on.png` 正常；`dmesg` 无 oops。

### 6.4 overlay plane 验证

```sh
# 查看 plane 列表：应有 primary + overlay 两个，overlay 格式含 AR24/XR24
modetest -M quard-display -p
```

记下 overlay plane ID（type 为 OVERLAY 的）与 connector/crtc ID。然后：

```sh
# atomic 设置主平面模式 + overlay 640x480 位于 (100,100)
modetest -M quard-display -a -s <conn_id>@<crtc_id>:1920x1080 \
    -P <ovl_plane_id>@<crtc_id>:640x480+100+100@AR24
```

停住时抓图 `/tmp/fb_overlay.png`：应在 (100,100) 处看到 640×480 的 overlay 图案（modetest 的 TILES 图案带透明区域）。

alpha 属性：

```sh
# 把 overlay 全局 alpha 设为 0x8000（约 50%）
modetest -M quard-display -a -s <conn_id>@<crtc_id>:1920x1080 \
    -P <ovl_plane_id>@<crtc_id>:640x480+100+100@AR24 \
    -w <ovl_plane_id>:alpha:32768
```

抓图 `/tmp/fb_overlay_alpha.png`：overlay 区域半透明，能看到底下的主平面彩条。

### 6.5 I2C / EEPROM 功能回归

```sh
i2cdetect -l
i2cdetect -y 0
i2cget -f -y 0 0x50 0x00
i2cset -f -y 0 0x50 0x10 0xab
i2cget -f -y 0 0x50 0x10
cat /sys/bus/i2c/devices/0-0050/eeprom | head -2
```

自查：与迁移前一致（`50: UU`、`0x00`、写入后 `0xab`、eeprom 首行正确）。

### 6.6 最终确认

1. `lsmod` 只有 `i2c_dev`，无 out-of-tree taint；
2. backlight 亮度可调且影响画面；
3. DPMS Off/On 画面黑/恢复；
4. overlay plane 显示与 alpha 混合生效；
5. I2C/EEPROM 功能不变。

---

## 收尾

- [x] 更新 `CLAUDE.md`：硬件表 Display 行补充 POWER/overlay 寄存器；决策补充 DPMS/背光/overlay/I2C 内置；状态勾选。
- [x] 更新 `ROOTFS_UPDATE.md` 6.1 节：模块列表只剩 `i2c-dev.ko`，I2C/EEPROM 内置。
- [x] 更新记忆文件 `project-quard-star-from-scratch.md` 与 `MEMORY.md`。

---

## 风险提示

1. **backlight.ko 残留**：`BACKLIGHT_CLASS_DEVICE=y` 后不再生成，overlay 与 target 里的旧 `.ko` 要删除。
2. **overlay 性能**：每次 `gfx_update` 全屏混合，1080p 下 TCG 变慢；验证用 640×480。
3. **`drm_universal_plane_init` 缺 `.destroy`**：`drm_mode_config_cleanup` 会调空指针；必须设 `.destroy = drm_plane_cleanup`。
4. **zpos**：所有 plane 都要有 zpos，primary 也要 `drm_plane_create_zpos_immutable_property(&priv->pipe.plane, 0)`。
5. **modetest `-w` DPMS**：需要 CRTC active；若 fbcon 未接管则无效。
6. **外部模块重编**：配置变动后建议重编 `quard_scratch`/`quard_gpio`。
