# Quard-Star Display 多 timing + 驱动移入内核树实施计划

> **执行方式：** 每一步都由你手动执行。每个 Task 包含「框架讲解」和「操作步骤 + 自查项」；按 Task 一条消息推进，检查点自行核对，遇到报错再把输出贴回来。
> **设计文档：** `docs/superpowers/specs/2026-12-20-display-multitiming-intree-design.md`

**目标：** 把 `quard-display` 驱动从单模式改为从 DT `display-timings` 读取 5 个模式，移入内核树 `drivers/gpu/drm/quard/` 并以 `CONFIG_DRM_QUARD=y` 内置编译，同时把 `CONFIG_DRM` 改为 `y`（顺带 `CONFIG_I2C=y`）。

**架构：** DT 提供 5 个 `display-timings`；驱动用 `of_get_display_timings()` + `videomode_from_timings()` + `drm_display_mode_from_videomode()` 解析出全部 `drm_display_mode`，connector `get_modes` 全部上报，`mode_valid` 用 `drm_mode_equal` 校验，`enable` 按当前 `adjusted_mode` 配置 QEMU 控制器。

**技术栈：** Linux 6.6.164 DRM/KMS、Buildroot 2024.02、QEMU 8.0.0、modetest。

---

## 约定

```sh
PROJECT=/home/wang/Wangxu-Embedded-Linux-board
CROSS=/opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu
BR=$PROJECT/buildroot-2024.02
OVERLAY=$BR/board/quard-star/rootfs-overlay
KERNEL=$PROJECT/linux/linux-6.6.164
```

> 内核命令都显式传 `ARCH=riscv CROSS_COMPILE=${CROSS}-`。

---

## Task 1: 设备树改为 5 档 timing

**Files:**
- Modify: `output/opensbi/quard_star.dts`
- Modify: `output/opensbi/quard_star_linux.dts`
- Modify（重写）: `output/lowlevelboot/fw_uboot.bin`

### 框架讲解

`of_get_display_timings()`（`drivers/video/of_display_timing.c`）会遍历 `display-timings` 的所有子节点，每个子节点解析为一个 `struct display_timing`；`native-mode` phandle 决定首选模式（`native_mode` 下标）。每个 timing 必须有完整的 `h/v` 前后肩、同步宽、`clock-frequency`，缺任意一项整个 `display-timings` 会解析失败。

### 1.1 两份 DTS 改写 `display` 节点

把现在的：

```dts
        display: display@10007000 {
            compatible = "quard,display";
            reg = <0x0 0x10007000 0x0 0x1000>;
            interrupt-parent = <&plic>;
            /* PLIC 中断源 16: VSYNC 帧中断 */
            interrupts = <16>;

            /* 面板时序: 1920x1080@60 (CEA-861 1080p60) */
            display-timings {
                native-mode = <&timing0>;
                timing0: timing0 {
                    /* 像素时钟 148.5 MHz */
                    clock-frequency = <148500000>;
                    /* 可见区域 */
                    hactive = <1920>;
                    vactive = <1080>;
                    /* 水平: 前肩 88, 同步宽 44, 后肩 148 -> htotal 2200 */
                    hfront-porch = <88>;
                    hsync-len = <44>;
                    hback-porch = <148>;
                    /* 垂直: 前肩 4, 同步宽 5, 后肩 36 -> vtotal 1125 */
                    vfront-porch = <4>;
                    vsync-len = <5>;
                    vback-porch = <36>;
                    /* 1 表示正极性/高有效 */
                    hsync-active = <1>;
                    vsync-active = <1>;
                    de-active = <1>;
                    pixelclk-active = <1>;
                };
            };
        };
```

替换为：

```dts
        display: display@10007000 {
            compatible = "quard,display";
            reg = <0x0 0x10007000 0x0 0x1000>;
            interrupt-parent = <&plic>;
            /* PLIC 中断源 16: VSYNC 帧中断 */
            interrupts = <16>;

            /* 面板支持的 5 档时序; native-mode 指定首选模式 */
            display-timings {
                native-mode = <&timing0>;

                /* 1920x1080@60 (CEA-861 1080p60), 148.5MHz, 2200x1125, 正同步 */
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

                /* 1280x720@60, 74.25MHz, 1650x750, 正同步 */
                timing1: timing1 {
                    clock-frequency = <74250000>;
                    hactive = <1280>;
                    vactive = <720>;
                    hfront-porch = <110>;
                    hsync-len = <40>;
                    hback-porch = <220>;
                    vfront-porch = <5>;
                    vsync-len = <5>;
                    vback-porch = <20>;
                    hsync-active = <1>;
                    vsync-active = <1>;
                    de-active = <1>;
                    pixelclk-active = <1>;
                };

                /* 1024x768@60 (XGA), 65MHz, 1344x806, 负同步 */
                timing2: timing2 {
                    clock-frequency = <65000000>;
                    hactive = <1024>;
                    vactive = <768>;
                    hfront-porch = <24>;
                    hsync-len = <136>;
                    hback-porch = <160>;
                    vfront-porch = <3>;
                    vsync-len = <6>;
                    vback-porch = <29>;
                    hsync-active = <0>;
                    vsync-active = <0>;
                    de-active = <1>;
                    pixelclk-active = <1>;
                };

                /* 800x600@60 (SVGA), 40MHz, 1056x628, 正同步 */
                timing3: timing3 {
                    clock-frequency = <40000000>;
                    hactive = <800>;
                    vactive = <600>;
                    hfront-porch = <40>;
                    hsync-len = <128>;
                    hback-porch = <88>;
                    vfront-porch = <1>;
                    vsync-len = <4>;
                    vback-porch = <23>;
                    hsync-active = <1>;
                    vsync-active = <1>;
                    de-active = <1>;
                    pixelclk-active = <1>;
                };

                /* 640x480@60 (VGA), 25.175MHz, 800x525, 负同步 */
                timing4: timing4 {
                    clock-frequency = <25175000>;
                    hactive = <640>;
                    vactive = <480>;
                    hfront-porch = <16>;
                    hsync-len = <96>;
                    hback-porch = <48>;
                    vfront-porch = <10>;
                    vsync-len = <2>;
                    vback-porch = <33>;
                    hsync-active = <0>;
                    vsync-active = <0>;
                    de-active = <1>;
                    pixelclk-active = <1>;
                };
            };
        };
```

### 1.2 编译打包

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

### 1.3 自查

```sh
dtc -I dtb -O dts $PROJECT/output/lowlevelboot/quard_star_linux.dtb | grep -A12 'timing1'
```

预期能看到 `timing1` 的 `hactive = <1280>` 等属性。此时旧驱动仍能工作（它只用 native-mode，即 timing0 1920×1080），可以先不启动验证。

---

## Task 2: 内核树内驱动 `drivers/gpu/drm/quard/`

**Files:**
- Create: `linux/linux-6.6.164/drivers/gpu/drm/quard/Kconfig`
- Create: `linux/linux-6.6.164/drivers/gpu/drm/quard/Makefile`
- Create: `linux/linux-6.6.164/drivers/gpu/drm/quard/quard_display.c`
- Modify: `linux/linux-6.6.164/drivers/gpu/drm/Kconfig`
- Modify: `linux/linux-6.6.164/drivers/gpu/drm/Makefile`

### 框架讲解

内置（`=y`）驱动与模块驱动的区别：

- 内置驱动的 probe 在启动时由 kernel initcall 自动执行，不需要 `modprobe`，`dmesg` 不再有 `loading out-of-tree module taints kernel`；
- 内置驱动不能用 `module_platform_driver()` 的 `module_exit` 部分，要使用 `builtin_platform_driver()`——它展开为 `device_initcall(platform_driver_register)`；
- 内置驱动调用的 DRM 符号必须来自内置的 `drm.o`/`drm_kms_helper.o`/`drm_dma_helper.o`，所以 `CONFIG_DRM=y` 必须先满足（Task 3）。

多模式核心流程：

- `of_get_display_timings()` 解析所有 timing 和 `native_mode` 下标；
- 对每个 timing 调 `videomode_from_timings(disp, &vm, i)` → `drm_display_mode_from_videomode(&vm, &priv->modes[i])`，得到带 `hdisplay/vdisplay/htotal/vtotal/clock/flags` 的 DRM 模式；
- `get_modes` 把全部模式 `drm_mode_duplicate()` 后 `drm_mode_probed_add()`，native 下标模式加 `DRM_MODE_TYPE_PREFERRED`；
- `mode_valid` 用 `drm_mode_equal(mode, &priv->modes[i])` 校验时序/时钟/极性完全一致；
- `enable` 从 `crtc_state->adjusted_mode` 读出当前选中的模式写入 WIDTH/HEIGHT/STRIDE。

### 2.1 创建目录与 Kconfig

```sh
mkdir -p $KERNEL/drivers/gpu/drm/quard
```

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
	help
	  DRM/KMS driver for the Quard-Star QEMU board display controller.
	  Supports multiple display-timings read from device tree.
```

`$KERNEL/drivers/gpu/drm/quard/Makefile`：

```makefile
# SPDX-License-Identifier: GPL-2.0-only
obj-$(CONFIG_DRM_QUARD) += quard_display.o
```

### 2.2 创建 `$KERNEL/drivers/gpu/drm/quard/quard_display.c`

```c
// SPDX-License-Identifier: GPL-2.0
/*
 * Quard-Star DRM/KMS 显示驱动（内核树内置驱动）
 *
 * 硬件：QEMU quard-display 控制器（MMIO 0x10007000，PLIC IRQ 16）
 * 框架：drm_simple_display_pipe + drm_gem_dma_helper + fbdev emulation + vblank
 * 多模式：从 DT display-timings 读取全部时序，connector 上报所有模式
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/err.h>
#include <linux/dma-mapping.h>
#include <linux/spinlock.h>
#include <linux/bitops.h>
#include <linux/kernel.h>
#include <video/display_timing.h>          /* struct display_timings */
#include <video/of_display_timing.h>       /* of_get_display_timings */
#include <video/videomode.h>               /* videomode_from_timings */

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
#include <drm/drm_print.h>                 /* drm_info/drm_err 宏 */
#include <drm/drm_probe_helper.h>
#include <drm/drm_simple_kms_helper.h>
#include <drm/drm_vblank.h>

/* ---------- 控制器寄存器偏移（与 QEMU quard_display.c 保持一致） ---------- */
#define QUARD_DISP_ID           0x00    /* 控制器 ID，应为 0x51534450 */
#define QUARD_DISP_CTRL         0x04    /* bit0: ENABLE */
#define QUARD_DISP_STATUS       0x08    /* bit0: VSYNC 脉冲（读清） */
#define QUARD_DISP_WIDTH        0x0c    /* 可见宽度（像素） */
#define QUARD_DISP_HEIGHT       0x10    /* 可见高度（像素） */
#define QUARD_DISP_STRIDE       0x14    /* 每行字节数 */
#define QUARD_DISP_FORMAT       0x18    /* 0=XRGB8888, 1=RGB565 */
#define QUARD_DISP_FB_BASE      0x1c    /* 帧缓冲物理基址（32 位） */
#define QUARD_DISP_VSYNC_CNT    0x20    /* 累计帧数 */
#define QUARD_DISP_IRQ_STATUS   0x24    /* bit0: VSYNC 中断挂起（W1C） */
#define QUARD_DISP_IRQ_ENABLE   0x28    /* bit0: VSYNC 中断使能 */

#define QUARD_DISP_CTRL_ENABLE      BIT(0)
#define QUARD_DISP_IRQ_VSYNC        BIT(0)
#define QUARD_DISP_FMT_XRGB8888     0
#define QUARD_DISP_FMT_RGB565       1

/*
 * 驱动私有结构：内嵌 struct drm_device，通过 devm_drm_dev_alloc 分配。
 * drm 必须是第一个成员，devm_drm_dev_alloc 的 container_of 偏移为 0。
 */
struct quard_display {
    struct drm_device drm;              /* DRM 设备核心对象 */
    void __iomem *base;                 /* 控制器寄存器映射基址 */
    int irq;                            /* Linux 中断号（virq） */
    struct drm_simple_display_pipe pipe;/* plane+crtc+encoder 三合一管道 */
    struct drm_connector connector;     /* 输出端口（DPI 类型） */
    struct drm_display_mode *modes;     /* 从 DT 解析出的全部模式数组 */
    unsigned int num_modes;             /* 模式数量 */
    unsigned int native_mode;           /* 首选模式在 modes[] 中的下标 */
    bool enabled;                       /* 控制器是否已使能（调试用） */
};

/* 从 drm_device 取回驱动私有结构（drm 是第一个成员，偏移 0） */
static inline struct quard_display *drm_to_quard(struct drm_device *drm)
{
    return container_of(drm, struct quard_display, drm);
}

/* 从 simple pipe 取回驱动私有结构 */
static inline struct quard_display *pipe_to_quard(struct drm_simple_display_pipe *pipe)
{
    return container_of(pipe, struct quard_display, pipe);
}

/* 支持的像素格式：与 QEMU 控制器的 FORMAT 寄存器对应 */
static const u32 quard_display_formats[] = {
    DRM_FORMAT_XRGB8888,
    DRM_FORMAT_RGB565,
};

/* ===================== simple display pipe 回调 ===================== */

/*
 * mode_valid: 校验用户态请求的模式是否在 DT 的 display-timings 列表里。
 * 用 drm_mode_equal 比较时序、像素时钟、同步极性、flags，全部一致才接受；
 * 由 DRM atomic check 与 connector probe 路径调用，不能访问并发修改的硬件状态。
 */
static enum drm_mode_status
quard_display_mode_valid(struct drm_simple_display_pipe *pipe,
                         const struct drm_display_mode *mode)
{
    struct quard_display *priv = pipe_to_quard(pipe);
    unsigned int i;

    for (i = 0; i < priv->num_modes; i++) {
        if (drm_mode_equal(mode, &priv->modes[i]))
            return MODE_OK;
    }
    return MODE_NOMODE;
}

/*
 * enable: CRTC 使能时由 atomic commit 的 commit_modeset_enables() 调用。
 * 把当前模式宽高、fb 的 stride/格式写入控制器，并打开 vblank 支持。
 */
static void quard_display_enable(struct drm_simple_display_pipe *pipe,
                                 struct drm_crtc_state *crtc_state,
                                 struct drm_plane_state *plane_state)
{
    struct quard_display *priv = pipe_to_quard(pipe);
    const struct drm_display_mode *mode = &crtc_state->adjusted_mode;
    struct drm_framebuffer *fb = plane_state->fb;
    u32 format = QUARD_DISP_FMT_XRGB8888;   /* 默认 XRGB8888 */
    u32 stride = mode->hdisplay * 4;        /* 无 fb 时的兜底 stride */

    if (fb) {
        /* 根据 fb 的实际像素格式选择控制器 FORMAT 编码 */
        if (fb->format->format == DRM_FORMAT_RGB565)
            format = QUARD_DISP_FMT_RGB565;
        stride = fb->pitches[0];            /* 使用 fb 的真实行跨度 */
    }

    /* 先清掉可能残留的 VSYNC 中断挂起位 */
    writel(QUARD_DISP_IRQ_VSYNC, priv->base + QUARD_DISP_IRQ_STATUS);
    /* 配置可见区域、行跨度、像素格式（后续切模式时也会再次写入） */
    writel(mode->hdisplay, priv->base + QUARD_DISP_WIDTH);
    writel(mode->vdisplay, priv->base + QUARD_DISP_HEIGHT);
    writel(stride, priv->base + QUARD_DISP_STRIDE);
    writel(format, priv->base + QUARD_DISP_FORMAT);
    /* 打开 VSYNC 中断和控制器使能 */
    writel(QUARD_DISP_IRQ_VSYNC, priv->base + QUARD_DISP_IRQ_ENABLE);
    writel(QUARD_DISP_CTRL_ENABLE, priv->base + QUARD_DISP_CTRL);

    priv->enabled = true;
    /* 通知 DRM core vblank 现在可用 */
    drm_crtc_vblank_on(&pipe->crtc);
}

/*
 * disable: CRTC 关闭时由 commit_modeset_disables() 调用。
 * 先关 vblank 再关硬件，避免关闭过程中 ISR 继续触发。
 */
static void quard_display_disable(struct drm_simple_display_pipe *pipe)
{
    struct quard_display *priv = pipe_to_quard(pipe);

    drm_crtc_vblank_off(&pipe->crtc);
    writel(0, priv->base + QUARD_DISP_CTRL);        /* 关控制器 */
    writel(0, priv->base + QUARD_DISP_IRQ_ENABLE);  /* 关 VSYNC 中断 */
    priv->enabled = false;
}

/*
 * update: plane 状态更新时由 atomic commit 的 commit_planes() 调用。
 * 把 framebuffer 的 DMA 物理地址写入 FB_BASE，并处理 page flip 完成事件。
 */
static void quard_display_update(struct drm_simple_display_pipe *pipe,
                                 struct drm_plane_state *old_state)
{
    struct quard_display *priv = pipe_to_quard(pipe);
    struct drm_crtc *crtc = &pipe->crtc;
    struct drm_plane_state *pstate = pipe->plane.state;
    struct drm_framebuffer *fb = pstate->fb;
    struct drm_pending_vblank_event *event = crtc->state->event;

    if (fb) {
        /* 从 GEM DMA 对象取物理/DMA 地址，写进控制器的 FB_BASE */
        dma_addr_t addr = drm_fb_dma_get_gem_addr(fb, pstate, 0);
        u32 format = (fb->format->format == DRM_FORMAT_RGB565) ?
                     QUARD_DISP_FMT_RGB565 : QUARD_DISP_FMT_XRGB8888;

        writel(lower_32_bits(addr), priv->base + QUARD_DISP_FB_BASE);
        /* 同时更新 stride/format，支持 plane 只换 fb 不重做 modeset 的情况 */
        writel(fb->pitches[0], priv->base + QUARD_DISP_STRIDE);
        writel(format, priv->base + QUARD_DISP_FORMAT);
    }

    if (event) {
        /* 取走事件，防止重复处理 */
        crtc->state->event = NULL;

        /*
         * event_lock 保护 vblank 事件链表与 refcount。
         * 若 CRTC 处于 active 且能成功增加 vblank 引用，就把事件挂到
         * 下一个 vblank（ISR 中 drm_crtc_handle_vblank 会触发发送）；
         * 否则直接发送，避免用户态永远等不到 page flip 完成。
         */
        spin_lock_irq(&crtc->dev->event_lock);
        if (crtc->state->active && drm_crtc_vblank_get(crtc) == 0)
            drm_crtc_arm_vblank_event(crtc, event);
        else
            drm_crtc_send_vblank_event(crtc, event);
        spin_unlock_irq(&crtc->dev->event_lock);
    }
}

/*
 * enable_vblank: core 需要 vblank 中断时调用（drm_crtc_vblank_get 等）。
 */
static int quard_display_enable_vblank(struct drm_simple_display_pipe *pipe)
{
    struct quard_display *priv = pipe_to_quard(pipe);

    writel(QUARD_DISP_IRQ_VSYNC, priv->base + QUARD_DISP_IRQ_ENABLE);
    return 0;
}

/*
 * disable_vblank: core 不再需要 vblank 中断时调用。
 * 只关中断使能位，不关控制器本身。
 */
static void quard_display_disable_vblank(struct drm_simple_display_pipe *pipe)
{
    struct quard_display *priv = pipe_to_quard(pipe);

    writel(0, priv->base + QUARD_DISP_IRQ_ENABLE);
}

/* simple display pipe 回调表：框架只通过这张表调用驱动 */
static const struct drm_simple_display_pipe_funcs quard_display_pipe_funcs = {
    .mode_valid = quard_display_mode_valid,
    .enable = quard_display_enable,
    .disable = quard_display_disable,
    .update = quard_display_update,
    .enable_vblank = quard_display_enable_vblank,
    .disable_vblank = quard_display_disable_vblank,
};

/* ===================== connector 回调 ===================== */

/*
 * get_modes: 向用户态报告 connector 支持的所有显示模式。
 * 遍历 DT 解析出的 modes[]，每个复制一份加入 probed_modes；
 * native 模式加 DRM_MODE_TYPE_PREFERRED 作为首选。
 */
static int quard_display_connector_get_modes(struct drm_connector *connector)
{
    struct quard_display *priv = drm_to_quard(connector->dev);
    unsigned int i;
    int count = 0;

    for (i = 0; i < priv->num_modes; i++) {
        struct drm_display_mode *mode;

        mode = drm_mode_duplicate(connector->dev, &priv->modes[i]);
        if (!mode)
            continue;

        mode->type = DRM_MODE_TYPE_DRIVER;
        if (i == priv->native_mode)
            mode->type |= DRM_MODE_TYPE_PREFERRED;

        drm_mode_probed_add(connector, mode);
        count++;
    }
    return count;
}

/* connector helper 回调表 */
static const struct drm_connector_helper_funcs quard_connector_helper_funcs = {
    .get_modes = quard_display_connector_get_modes,
};

/*
 * connector 回调表：
 * - reset/duplicate/destroy 使用 DRM atomic helper 的通用实现；
 * - fill_modes 调用 drm_helper_probe_single_connector_modes 走 get_modes；
 * - 不实现 .destroy：drmm_connector_init 已注册托管清理；
 * - 不实现 .detect：默认视为 connected（面板固定连接）。
 */
static const struct drm_connector_funcs quard_connector_funcs = {
    .reset = drm_atomic_helper_connector_reset,
    .fill_modes = drm_helper_probe_single_connector_modes,
    .atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
    .atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

/* ===================== 中断处理 ===================== */

/*
 * ISR: VSYNC 帧中断。
 * 中断上下文中不能睡眠；只做三件事：判断来源、W1C 清中断、通知 vblank core。
 */
static irqreturn_t quard_display_irq(int irq, void *data)
{
    struct quard_display *priv = data;
    u32 status;

    /* 读取中断状态寄存器 */
    status = readl(priv->base + QUARD_DISP_IRQ_STATUS);
    if (!(status & QUARD_DISP_IRQ_VSYNC))
        return IRQ_NONE;                /* 不是本设备的中断 */

    /* W1C：写回状态位清除挂起，避免中断风暴 */
    writel(status, priv->base + QUARD_DISP_IRQ_STATUS);

    /* 通知 DRM core 一次 vblank 到来，可能触发 page flip 完成事件 */
    drm_crtc_handle_vblank(&priv->pipe.crtc);
    return IRQ_HANDLED;
}

/* ===================== DRM driver 定义 ===================== */

/*
 * mode_config 回调表：
 * - fb_create: GEM framebuffer helper 创建 framebuffer
 * - atomic_check/atomic_commit: DRM atomic 通用 helper
 */
static const struct drm_mode_config_funcs quard_mode_config_funcs = {
    .fb_create = drm_gem_fb_create,
    .atomic_check = drm_atomic_helper_check,
    .atomic_commit = drm_atomic_helper_commit,
};

/* 生成 file_operations：drm_open/ioctl/mmap 等，绑定 GEM DMA mmap 回调 */
DEFINE_DRM_GEM_DMA_FOPS(quard_display_fops);

/*
 * DRM driver 描述：
 * - driver_features: 支持 modeset、GEM、atomic
 * - DRM_GEM_DMA_DRIVER_OPS: 提供 dumb_create 与 PRIME import 回调
 */
static const struct drm_driver quard_display_driver = {
    .driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
    .name = "quard-display",
    .desc = "Quard-Star Display Controller",
    .date = "20261220",
    .major = 1,
    .minor = 0,
    .patchlevel = 0,
    .fops = &quard_display_fops,
    DRM_GEM_DMA_DRIVER_OPS,
};

/* ===================== 多模式解析 ===================== */

/*
 * quard_parse_timings: 从 DT display-timings 解析全部模式。
 *
 * 流程：
 * 1. of_get_display_timings(dev->of_node) 得到 display_timings 数组；
 * 2. drmm_kcalloc 分配 modes 数组（托管于 drm_device 生命周期）；
 * 3. 每个 timing 用 videomode_from_timings() 取出 typ 值，
 *    drm_display_mode_from_videomode() 转成 drm_display_mode；
 * 4. 记录 native_mode 下标；解析完成后释放 display_timings。
 */
static int quard_parse_timings(struct quard_display *priv)
{
    struct drm_device *drm = &priv->drm;
    struct display_timings *timings;
    struct videomode vm;
    unsigned int i;
    int ret;

    timings = of_get_display_timings(drm->dev->of_node);
    if (!timings) {
        drm_err(drm, "failed to parse display-timings from DT\n");
        return -EINVAL;
    }

    if (!timings->num_timings) {
        drm_err(drm, "display-timings has no timings\n");
        display_timings_release(timings);
        return -EINVAL;
    }

    priv->modes = drmm_kcalloc(drm, timings->num_timings,
                               sizeof(*priv->modes), GFP_KERNEL);
    if (!priv->modes) {
        display_timings_release(timings);
        return -ENOMEM;
    }

    for (i = 0; i < timings->num_timings; i++) {
        ret = videomode_from_timings(timings, &vm, i);
        if (ret) {
            drm_err(drm, "failed to get timing %u: %d\n", i, ret);
            display_timings_release(timings);
            return ret;
        }
        drm_display_mode_from_videomode(&vm, &priv->modes[i]);
        /* 标记驱动自带的模式；首选模式在 get_modes 中标记 */
        priv->modes[i].type = DRM_MODE_TYPE_DRIVER;
    }

    priv->num_modes = timings->num_timings;
    priv->native_mode = timings->native_mode;
    if (priv->native_mode >= priv->num_modes)
        priv->native_mode = 0;

    display_timings_release(timings);

    for (i = 0; i < priv->num_modes; i++)
        drm_info(drm, "mode %u: %s clock=%d kHz\n", i,
                 priv->modes[i].name, priv->modes[i].clock);
    return 0;
}

/* ===================== probe / remove ===================== */

/*
 * probe: 平台设备匹配 "quard,display" 后调用（内置驱动在启动时自动执行）。
 * 顺序：分配 drm_device → 映射寄存器/取中断 → 解析多模式 → 初始化 mode_config
 *       → 创建 connector 和 simple pipe → 初始化 vblank → 请求中断
 *       → 注册 DRM 设备 → 初始化 fbdev 模拟。
 */
static int quard_display_probe(struct platform_device *pdev)
{
    struct quard_display *priv;
    struct drm_device *drm;
    unsigned int max_w = 0, max_h = 0, i;
    int ret;

    /* 分配并初始化 drm_device（devm 托管，probe 失败/卸载时自动释放） */
    priv = devm_drm_dev_alloc(&pdev->dev, &quard_display_driver,
                              struct quard_display, drm);
    if (IS_ERR(priv))
        return PTR_ERR(priv);
    drm = &priv->drm;

    /* 映射控制器 MMIO 寄存器（reg[0]） */
    priv->base = devm_platform_ioremap_resource(pdev, 0);
    if (IS_ERR(priv->base))
        return PTR_ERR(priv->base);

    /* 获取并映射 DT 的 interrupts 属性到 Linux virq */
    priv->irq = platform_get_irq(pdev, 0);
    if (priv->irq < 0)
        return priv->irq;

    /* 控制器 FB_BASE 只有 32 位，限制 DMA 地址为 32 位；512MB 内存在范围内 */
    ret = dma_set_mask_and_coherent(drm->dev, DMA_BIT_MASK(32));
    if (ret)
        return ret;

    /* 从 DT display-timings 解析全部模式 */
    ret = quard_parse_timings(priv);
    if (ret)
        return ret;

    /* 计算最大宽高，用于 mode_config 的上下限 */
    for (i = 0; i < priv->num_modes; i++) {
        max_w = max(max_w, priv->modes[i].hdisplay);
        max_h = max(max_h, priv->modes[i].vdisplay);
    }

    /* 初始化 DRM mode_config（drmm 托管清理） */
    ret = drmm_mode_config_init(drm);
    if (ret)
        return ret;

    /* 设置 mode_config 的宽高限制与 fbdev 首选色深 */
    drm->mode_config.min_width = 0;
    drm->mode_config.min_height = 0;
    drm->mode_config.max_width = max_w;
    drm->mode_config.max_height = max_h;
    drm->mode_config.preferred_depth = 32;
    drm->mode_config.funcs = &quard_mode_config_funcs;

    /* 初始化 connector：类型 DPI，由 drmm 托管 cleanup */
    ret = drmm_connector_init(drm, &priv->connector, &quard_connector_funcs,
                              DRM_MODE_CONNECTOR_DPI, NULL);
    if (ret) {
        dev_err(&pdev->dev, "failed to init connector: %d\n", ret);
        return ret;
    }
    /* 挂上 connector helper（提供 get_modes） */
    drm_connector_helper_add(&priv->connector, &quard_connector_helper_funcs);

    /*
     * 初始化 simple display pipe：
     * 同时创建 plane、crtc、encoder，并把 connector 挂到 encoder 上；
     * formats 数组决定 core 向用户态暴露哪些像素格式。
     */
    ret = drm_simple_display_pipe_init(drm, &priv->pipe,
                                       &quard_display_pipe_funcs,
                                       quard_display_formats,
                                       ARRAY_SIZE(quard_display_formats),
                                       NULL, &priv->connector);
    if (ret) {
        dev_err(&pdev->dev, "failed to init display pipe: %d\n", ret);
        return ret;
    }

    /* 初始化 vblank 支持：1 个 CRTC；core 将不再伪造 vblank 事件 */
    ret = drm_vblank_init(drm, 1);
    if (ret) {
        dev_err(&pdev->dev, "failed to init vblank: %d\n", ret);
        return ret;
    }

    /* 重置所有 DRM 对象的 atomic 状态到初始值 */
    drm_mode_config_reset(drm);

    /* 请求 VSYNC 中断（devm 托管，probe 失败时自动 free_irq） */
    ret = devm_request_irq(&pdev->dev, priv->irq, quard_display_irq, 0,
                           "quard-display", priv);
    if (ret) {
        dev_err(&pdev->dev, "failed to request irq %d: %d\n", priv->irq, ret);
        return ret;
    }

    /* 注册 DRM 设备：此时 /dev/dri/card0 才出现，用户态可以访问 */
    ret = drm_dev_register(drm, 0);
    if (ret) {
        dev_err(&pdev->dev, "failed to register drm device: %d\n", ret);
        return ret;
    }

    /* 初始化 connector 轮询（无热插拔硬件，但保持 DRM 常规流程） */
    drm_kms_helper_poll_init(drm);

    /*
     * fbdev 模拟：必须在 drm_dev_register() 之后调用，
     * 会创建 /dev/fb0 并让 fbcon 把控制台文本画到该 fb 上。
     * fbdev 默认使用 native_mode 对应的分辨率。
     */
    drm_fbdev_dma_setup(drm, 32);

    /* 保存 drm_device（内置驱动无模块卸载路径，保留便于统一风格） */
    platform_set_drvdata(pdev, drm);

    dev_info(&pdev->dev,
             "Quard-Star display registered: %u modes, native=%s, id=0x%08x, irq=%d\n",
             priv->num_modes, priv->modes[priv->native_mode].name,
             readl(priv->base + QUARD_DISP_ID), priv->irq);
    return 0;
}

/*
 * remove: 驱动解绑时调用，按注册相反顺序注销。
 */
static int quard_display_remove(struct platform_device *pdev)
{
    struct drm_device *drm = platform_get_drvdata(pdev);

    drm_dev_unregister(drm);            /* 注销 /dev/dri/card0 等 */
    drm_kms_helper_poll_fini(drm);      /* 停轮询 */
    drm_atomic_helper_shutdown(drm);    /* 关闭显示管线（disable 回调） */
    return 0;
}

/* DT 匹配表：compatible = "quard,display" */
static const struct of_device_id quard_display_of_match[] = {
    { .compatible = "quard,display" },
    { }
};
MODULE_DEVICE_TABLE(of, quard_display_of_match);

/*
 * 平台驱动：匹配 platform bus 上的设备节点。
 * 内置（=y）驱动使用 builtin_platform_driver()，展开为 device_initcall，
 * 启动时自动注册 platform driver，不需要 modprobe。
 */
static struct platform_driver quard_display_platform_driver = {
    .probe = quard_display_probe,
    .remove = quard_display_remove,
    .driver = {
        .name = "quard-display",
        .of_match_table = quard_display_of_match,
    },
};
builtin_platform_driver(quard_display_platform_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Wang Xu");
MODULE_DESCRIPTION("Quard-Star DRM/KMS display driver");
```

### 2.3 接入 DRM Kconfig 与 Makefile

`$KERNEL/drivers/gpu/drm/Kconfig`：在 `source "drivers/gpu/drm/tiny/Kconfig"` 之后追加一行：

```text
source "drivers/gpu/drm/quard/Kconfig"
```

`$KERNEL/drivers/gpu/drm/Makefile`：在 `obj-y			+= tiny/` 之后追加一行：

```makefile
obj-$(CONFIG_DRM_QUARD)	+= quard/
```

### 2.4 自查

```sh
ls -l $KERNEL/drivers/gpu/drm/quard/
grep -n "quard" $KERNEL/drivers/gpu/drm/Kconfig $KERNEL/drivers/gpu/drm/Makefile
```

预期 3 个源文件存在，Kconfig/Makefile 各有一行 `quard`。

---

## Task 3: 内核配置（DRM=y、I2C=y、DRM_QUARD=y）与编译

**Files:**
- Modify: `$KERNEL/.config`
- Build: `$KERNEL/arch/riscv/boot/Image`、`$KERNEL/**/*.ko`
- Modify: `output/lowlevelboot/fw_uboot.bin`（pflash `0x400000`）

### 框架讲解

`CONFIG_DRM_QUARD` 是 `bool` 且 `depends on DRM=y`，所以必须把 `CONFIG_DRM` 从 `m` 改为 `y`。`DRM` 的 Kconfig 里有 `select I2C`，`DRM=y` 会强制 `CONFIG_I2C=y`：`i2c-core` 编入 `vmlinux`，不再生成 `i2c-core.ko`；`I2C_CHARDEV` 仍为 `m`，`i2c-dev.ko` 会依赖内置 i2c-core 正常加载。

`DRM_KMS_HELPER`、`DRM_GEM_DMA_HELPER` 随 `DRM=y` 和 `DRM_QUARD` 的 `select` 变为 `y`，`drm.ko`/`drm_kms_helper.ko`/`drm_dma_helper.ko` 不再生成。

### 3.1 修改配置

```sh
cd $KERNEL

# DRM 改为内置（会连带 select I2C=y 和 DRM_KMS_HELPER=y 等）
./scripts/config --enable DRM
# 新增的 Quard 显示驱动，内置
./scripts/config --enable DRM_QUARD
# 重新对齐依赖；同时确认 CMA 仍开启
make ARCH=riscv CROSS_COMPILE=${CROSS}- olddefconfig

# 检查结果
grep -E '^CONFIG_(DRM|DRM_QUARD|DRM_KMS_HELPER|DRM_GEM_DMA_HELPER|DRM_PANEL_ORIENTATION_QUIRKS|DRM_FBDEV_EMULATION|I2C|I2C_CHARDEV|CMA|DMA_CMA|CMA_SIZE_MBYTES|VIDEOMODE_HELPERS)=' .config
grep -E '^CONFIG_DRM=' .config
```

自查：

- `CONFIG_DRM=y`
- `CONFIG_DRM_QUARD=y`
- `CONFIG_DRM_KMS_HELPER=y`
- `CONFIG_DRM_GEM_DMA_HELPER=y`
- `CONFIG_DRM_PANEL_ORIENTATION_QUIRKS=y`
- `CONFIG_I2C=y`
- `CONFIG_I2C_CHARDEV=m`
- `CONFIG_CMA=y`、`CONFIG_DMA_CMA=y`、`CONFIG_CMA_SIZE_MBYTES=64`
- `CONFIG_VIDEOMODE_HELPERS=y`
- `CONFIG_DRM_FBDEV_EMULATION=y`

若 `CONFIG_DRM_QUARD` 没有出现在 `.config`，检查 Task 2 的 `drivers/gpu/drm/Kconfig` 是否 source 了 `quard/Kconfig` 且 `make olddefconfig` 成功。

### 3.2 编译 Image 与模块

```sh
cd $KERNEL
make ARCH=riscv CROSS_COMPILE=${CROSS}- -j$(nproc) Image
make ARCH=riscv CROSS_COMPILE=${CROSS}- -j$(nproc) modules
```

自查：

- 无 error；
- `grep -i quard System.map | head` 能看到 `quard_display_probe` 等符号（证明内置编入 Image）；
- `ls drivers/gpu/drm/drm.ko drivers/gpu/drm/drm_kms_helper.ko drivers/gpu/drm/drm_dma_helper.ko` 应报 `No such file`（已内置，不再生成模块）；
- `ls drivers/gpu/drm/*.ko` 仍有 radeon/nouveau/sun4i 等无关模块，可忽略；`i2c-core.ko` 不再生成。

### 3.3 核对 Image 大小

```sh
cd $KERNEL
stat -c '%s %n' arch/riscv/boot/Image
od -An -tx8 -j 8 -N 16 arch/riscv/boot/Image
```

自查：

- 文件大小 < `0x1500000`（22020096 字节，21MB）；
- `0x80200000 + image_size < 0x82000000`。

若超 21MB，先尝试关闭不用的 DRM 驱动模块（它们已编译为模块，不占 Image，通常不影响）；若仍超，需调整 `boot.cmd` 的 `kernel_size`（最大到 pflash 槽 `0x400000~0x1900000` 的 21MB 以内，且须保证 Image 结束地址 < 0x82000000）。

### 3.4 写入 pflash

```sh
dd if=$KERNEL/arch/riscv/boot/Image \
   of=$PROJECT/output/lowlevelboot/fw_uboot.bin \
   conv=notrunc bs=1k seek=4096 status=none
```

---

## Task 4: 清理 rootfs overlay 与开机脚本

**Files:**
- Modify: `$OVERLAY/etc/init.d/S99quard-modules`
- Delete: `$OVERLAY/lib/modules/6.6.164/` 下旧 DRM/显示/ i2c-core 模块
- Replace: `$PROJECT/output/rootfs.ext4`

### 框架讲解

`quard_display` 内置后，启动时自动 probe；`drm`/`drm_kms_helper`/`drm_dma_helper`/`drm_panel_orientation_quirks`/`i2c_core` 都编入 Image，不再需要模块文件。overlay 里保留的旧 `.ko` 虽然加载会失败/多余，必须清理；`S99quard-modules` 只保留仍为模块的 `i2c_dev`、`quard_i2c`、`quard_eeprom`。

### 4.1 删除旧模块文件

```sh
PROJECT=/home/wang/Wangxu-Embedded-Linux-board
OVERLAY=$PROJECT/buildroot-2024.02/board/quard-star/rootfs-overlay

# 删除已内置的 DRM 模块、i2c-core 和旧的外部显示驱动
rm -f $OVERLAY/lib/modules/6.6.164/kernel/drivers/gpu/drm/drm.ko \
      $OVERLAY/lib/modules/6.6.164/kernel/drivers/gpu/drm/drm_kms_helper.ko \
      $OVERLAY/lib/modules/6.6.164/kernel/drivers/gpu/drm/drm_dma_helper.ko \
      $OVERLAY/lib/modules/6.6.164/kernel/drivers/gpu/drm/drm_panel_orientation_quirks.ko \
      $OVERLAY/lib/modules/6.6.164/kernel/drivers/i2c/i2c-core.ko \
      $OVERLAY/lib/modules/6.6.164/extra/quard_display.ko

# 清理空目录（可选）
rmdir $OVERLAY/lib/modules/6.6.164/kernel/drivers/gpu/drm 2>/dev/null
rmdir $OVERLAY/lib/modules/6.6.164/kernel/drivers/video/backlight 2>/dev/null
rmdir $OVERLAY/lib/modules/6.6.164/kernel/drivers/gpu 2>/dev/null
rmdir $OVERLAY/lib/modules/6.6.164/kernel/drivers/video 2>/dev/null

find $OVERLAY/lib -type f | sort
```

自查：应只看到 `i2c-dev.ko`（`kernel/drivers/i2c/`）和 `quard_i2c.ko`、`quard_eeprom.ko`（`extra/`）。

### 4.2 修改 `S99quard-modules`

把 `$OVERLAY/etc/init.d/S99quard-modules` 改为：

```sh
#!/bin/sh
# 开机自动加载 Quard-Star 仍为模块的外设驱动
# 注意：quard_display、drm、drm_kms_helper、drm_dma_helper、i2c-core 已内置进内核，
#       不再需要 modprobe。

case "$1" in
    start)
        echo "Loading Quard-Star modules..."
        /sbin/depmod
        for m in i2c_dev quard_i2c quard_eeprom; do
            /sbin/modprobe "$m"
        done
        ;;
    stop)
        for m in quard_eeprom quard_i2c i2c_dev; do
            /sbin/rmmod "$m" 2>/dev/null
        done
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

确认可执行权限：

```sh
chmod +x $OVERLAY/etc/init.d/S99quard-modules
```

### 4.3 删除旧外部驱动目录

```sh
rm -rf $PROJECT/drivers/quard_display
ls $PROJECT/drivers/
```

（`quard_scratch`、`quard_gpio`、`quard_i2c`、`quard_eeprom` 保留，`quard_display` 已移入内核树。）

### 4.4 重建 rootfs 并替换

```sh
cd $PROJECT/buildroot-2024.02
make -j$(nproc)

find output/target/lib/modules/6.6.164 -type f | sort
ls -l output/target/usr/bin/modetest
ls -l output/target/etc/init.d/S99quard-modules
```

自查：

- target 下 `lib/modules/6.6.164` 只有 `i2c-dev.ko`、`quard_i2c.ko`、`quard_eeprom.ko`（旧 DRM 模块已不在）；
- `modetest` 存在；
- 脚本可执行。

替换 rootfs：

```sh
cp $PROJECT/buildroot-2024.02/output/images/rootfs.ext4 $PROJECT/output/rootfs.ext4
```

---

## Task 5: 启动与多模式验证

### 5.1 启动并检查内置驱动

```sh
cd $PROJECT
./run.sh
```

登录后：

```sh
# 内置驱动自动 probe，无需 modprobe
dmesg | grep -iE 'quard|drm|fb0|Console: switching'

# 确认模块列表：DRM/i2c-core 已内置，不再出现
lsmod

# 检查 DRM 设备与 5 个模式
ls /dev/dri/
cat /sys/class/drm/card0-DPI-1/modes
cat /sys/class/drm/card0-DPI-1/status
cat /sys/class/graphics/fb0/virtual_size
```

自查：

- `dmesg` 出现 `Quard-Star display registered: 5 modes, native=1920x1080, id=0x51534450, irq=...`；
- 无 `loading out-of-tree module taints kernel`；
- `ls/dri` 有 `card0`；
- `modes` 输出 5 行：`1920x1080`、`1280x720`、`1024x768`、`800x600`、`640x480`（顺序由 DRM 排序，`1920x1080` 为 preferred）；
- `status` 为 `connected`；
- `virtual_size` 为 `1920,1080`（fbdev 默认用 native mode）；
- `lsmod` 有 `i2c_dev`/`quard_i2c`/`quard_eeprom`，无 `drm`/`drm_kms_helper`/`drm_dma_helper`/`i2c_core`。

### 5.2 modetest 资源列表

```sh
modetest -M quard-display
modetest -M quard-display -p
```

自查：connector `DPI-1` 的 modes 列表包含 5 个模式；记下 connector ID 和 CRTC ID（如 `32@31`，以实际输出为准）。

### 5.3 逐个模式切换并抓图

需要 QMP 抓图时，先在 `run.sh` 中保留/加上：

```sh
-qmp unix:/tmp/quard-qmp.sock,server=on,wait=off \
```

启动前删旧 socket：`rm -f /tmp/quard-qmp.sock`。

host 侧抓图脚本（任意 host 终端，或 `Ctrl-a c` 切 QEMU monitor 执行 `screendump /tmp/fb_<w>x<h>.png -f png`）：

```sh
cat > /tmp/qmp_dump.sh <<'EOF'
#!/bin/sh
# 用法: /tmp/qmp_dump.sh /tmp/fb.png
python3 - "$1" <<'PY'
import socket, sys
out = sys.argv[1]
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect('/tmp/quard-qmp.sock')
f = s.makefile('rwb')
f.readline()
f.write(b'{"execute":"qmp_capabilities"}\n'); f.flush(); f.readline()
cmd = ('{"execute":"screendump","arguments":{"filename":"%s","format":"png"}}\n' % out).encode()
f.write(cmd); f.flush()
print(f.readline().decode())
PY
EOF
chmod +x /tmp/qmp_dump.sh
```

**方法 A（推荐，不需要另开终端）**：guest 里运行 `modetest` 停住后，按 `Ctrl-a c` 切到 `(qemu)`，执行：

```text
screendump /tmp/fb_1280x720.png -f png
```

再 `Ctrl-a c` 切回 guest，按回车退出 modetest。

guest 端逐个执行（替换 `<conn>@<crtc>` 为实际 ID）：

```sh
modetest -M quard-display -s <conn>@<crtc>:1280x720
# 停住时抓图 /tmp/fb_1280x720.png，然后回车退出

modetest -M quard-display -s <conn>@<crtc>:1024x768
# 抓图 /tmp/fb_1024x768.png

modetest -M quard-display -s <conn>@<crtc>:800x600
# 抓图 /tmp/fb_800x600.png

modetest -M quard-display -s <conn>@<crtc>:640x480
# 抓图 /tmp/fb_640x480.png

modetest -M quard-display -s <conn>@<crtc>:1920x1080
# 抓图 /tmp/fb_1920x1080.png
```

自查：每次 `file /tmp/fb_<w>x<h>.png` 显示对应尺寸（如 `1280 x 720`），图片内容为 SMPTE 彩条。

### 5.4 vblank/page flip 与 atomic

```sh
modetest -M quard-display -s <conn>@<crtc>:1280x720 -v
modetest -M quard-display -s <conn>@<crtc>:1920x1080 -v
modetest -M quard-display -a -s <conn>@<crtc>:1024x768
```

自查：

- `-v` 保持打印 `freq: ... Hz`（TCG 下可能低于 60），回车可退出；
- `-a`（atomic commit）无报错；
- `dmesg` 无 oops/warning。

### 5.5 最终确认

1. 内置驱动自动 probe，5 个模式全部出现在 `modes` 和 `modetest`；
2. 5 个模式都能 `-s` 切换，QMP screendump 得到对应尺寸 PNG；
3. `-v` page flip 正常；
4. `lsmod` 中无 DRM/i2c-core 模块，证明已内置。

---

## 收尾

- [ ] 更新 `CLAUDE.md`：驱动目录改为 `linux/linux-6.6.164/drivers/gpu/drm/quard/`；决策补充 DRM=y/I2C=y/DRM_QUARD=y；状态补充多 timing；约束补充 I2C 内置副作用和 overlay 清理。
- [ ] 更新 `ROOTFS_UPDATE.md` 6.1 节：说明 DRM/I2C 内置后的模块列表与 S99 脚本。
- [ ] 更新记忆文件 `project-quard-star-from-scratch.md` 与 `MEMORY.md`。

---

## 风险提示

1. **Image 超 21MB**：检查 `stat` 与 `od` 输出；不要直接改大 `kernel_size` 超过 pflash 槽 21MB。
2. **`drivers/gpu/drm/Kconfig` 漏 source**：`CONFIG_DRM_QUARD` 不出现；按 Task 2.3 检查。
3. **`DRM_QUARD` 选 `y` 但 `DRM` 还是 `m`**：Kconfig `depends on DRM=y` 会隐藏该选项；必须先把 `CONFIG_DRM` 设为 `y` 再 `olddefconfig`。
4. **`i2c-core.ko` 未从 overlay 删除**：`modprobe i2c_core` 报找不到模块（文件已不生成），S99 脚本会失败；按 Task 4 清理。
5. **`drm_panel.c` 编译/链接错误**：`BACKLIGHT_CLASS_DEVICE=m` 时 `drm_panel_of_backlight()` 被 `IS_REACHABLE` 屏蔽，若出现 `backlight_enable` 未定义，检查 `CONFIG_BACKLIGHT_CLASS_DEVICE` 状态或将其设为 `y`。
6. **DT timing 解析失败**：检查 5 个 timing 每个都有全部字段（缺 `clock-frequency` 或前后肩会导致 `of_get_display_timings` 返回 NULL，probe 报 `failed to parse display-timings from DT`）。
7. **modetest 模式名不匹配**：`drm_mode_set_name()` 生成 `WxH` 名字；modetest 的 `<WxH>` 会从 connector mode 列表中按名字查找，若找不到检查 `modes` 输出顺序和拼写。
