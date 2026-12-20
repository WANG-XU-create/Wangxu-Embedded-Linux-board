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
#include <linux/backlight.h>

#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_blend.h>
#include <drm/drm_plane.h>
#include <drm/drm_rect.h>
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
#define QUARD_DISP_POWER        0x2c    /* bit0 PANEL_ON; bit[23:16] BACKLIGHT 0..100 */
#define QUARD_DISP_OV_BASE      0x30    /* overlay 帧缓冲物理基址（32 位） */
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
    struct backlight_device *bl;        /* backlight 子系统设备 */
    int brightness;                     /* 当前背光亮度 0..100 */
    struct drm_plane overlay;           /* overlay plane（ARGB8888/XRGB8888 + alpha） */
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

/* overlay plane 支持的像素格式：ARGB8888（带 alpha）和 XRGB8888 */
static const u32 quard_overlay_formats[] = {
    DRM_FORMAT_ARGB8888,
    DRM_FORMAT_XRGB8888,
};

/* overlay plane 的 drm_plane_funcs：用 atomic helper 做 state 管理，destroy 交给 drm_plane_cleanup */
static const struct drm_plane_funcs quard_overlay_plane_funcs = {
    .update_plane = drm_atomic_helper_update_plane,
    .disable_plane = drm_atomic_helper_disable_plane,
    .destroy = drm_plane_cleanup,
    .reset = drm_atomic_helper_plane_reset,
    .atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state,
    .atomic_destroy_state = drm_atomic_helper_plane_destroy_state,
};

/*
 * quard_overlay_atomic_check: 校验 overlay 状态。
 * 不允许缩放；允许定位（由 QEMU 裁剪到屏幕内）；允许 CRTC 未使能时更新。
 */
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

    return drm_atomic_helper_check_plane_state(new_state, crtc_state,
                                               DRM_PLANE_NO_SCALING,
                                               DRM_PLANE_NO_SCALING,
                                               true, true);
}

/*
 * quard_overlay_atomic_update: 把 overlay framebuffer 与位置/alpha 写入控制器寄存器。
 * 由 atomic commit 的 commit_planes() 调用。
 */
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

/* quard_overlay_atomic_disable: overlay 关闭时关闭控制器 overlay 使能位 */
static void quard_overlay_atomic_disable(struct drm_plane *plane,
                                         struct drm_atomic_state *state)
{
    struct quard_display *priv = container_of(plane, struct quard_display, overlay);

    writel(0, priv->base + QUARD_DISP_OV_CTRL);
}

/* overlay plane 的 drm_plane_helper_funcs */
static const struct drm_plane_helper_funcs quard_overlay_helper_funcs = {
    .atomic_check = quard_overlay_atomic_check,
    .atomic_update = quard_overlay_atomic_update,
    .atomic_disable = quard_overlay_atomic_disable,
};

/*
 * quard_bl_update_status: backlight core 在亮度/电源变化时调用。
 * 把亮度写入控制器 POWER 寄存器；面板使能时 PANEL_ON=1，否则写 0。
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
    /* 配置可见区域、行跨度、像素格式（切模式时会被再次调用写入新值） */
    writel(mode->hdisplay, priv->base + QUARD_DISP_WIDTH);
    writel(mode->vdisplay, priv->base + QUARD_DISP_HEIGHT);
    writel(stride, priv->base + QUARD_DISP_STRIDE);
    writel(format, priv->base + QUARD_DISP_FORMAT);
    /* 打开 VSYNC 中断和控制器使能 */
    writel(QUARD_DISP_IRQ_VSYNC, priv->base + QUARD_DISP_IRQ_ENABLE);
    writel(QUARD_DISP_CTRL_ENABLE, priv->base + QUARD_DISP_CTRL);

    priv->enabled = true;
    /* 面板上电并恢复背光亮度 */
    writel(QUARD_DISP_POWER_PANEL_ON | ((u32)priv->brightness << 16),
           priv->base + QUARD_DISP_POWER);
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
    writel(0, priv->base + QUARD_DISP_POWER);      /* 面板下电、背光关 */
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

    /* 初始化 connector 轮询（无热插拔硬件，但保持 DRM 常规流程） */
    drm_kms_helper_poll_init(drm);

    /*
     * fbdev 模拟：必须在 drm_dev_register() 之后调用，
     * 会创建 /dev/fb0 并让 fbcon 把控制台文本画到该 fb 上。
     * fbdev 默认使用 preferred 模式（native_mode）对应的分辨率。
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