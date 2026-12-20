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
#include "exec/address-spaces.h"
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

#define QUARD_DISP_POWER        0x2c    /* bit0 PANEL_ON; bit[23:16] BACKLIGHT 0..100 */
#define QUARD_DISP_OV_BASE      0x30    /* overlay 帧缓冲物理基址（32 位） */
#define QUARD_DISP_OV_WIDTH     0x34    /* overlay 宽度（像素） */
#define QUARD_DISP_OV_HEIGHT    0x38    /* overlay 高度（像素） */
#define QUARD_DISP_OV_STRIDE    0x3c    /* overlay 每行字节数 */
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
    case QUARD_DISP_STATUS: {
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
        s->irq_status &= ~(uint32_t)value;
        quard_display_update_irq(s);
        break;
    case QUARD_DISP_IRQ_ENABLE:
        s->irq_enable = value & QUARD_DISP_IRQ_VSYNC;
        quard_display_update_irq(s);
        break;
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

/*
 * quard_overlay_valid: overlay 是否处于可绘制状态。
 * 需要 OV_CTRL.ENABLE、尺寸在限制内、基址非 0、格式合法、stride 足够。
 */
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

/*
 * quard_overlay_blend_row: 把一行 overlay 像素按 alpha 混合到 surface 行。
 * 有效 alpha = 像素 alpha * 全局 OV_ALPHA / 0xffff；RGB565/XRGB8888 视为不透明。
 * bright<100 时对 overlay 像素同样做背光压暗。
 */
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

/*
 * quard_display_blend_overlay: 把 overlay 帧缓冲混合到 surface。
 * 用 address_space_read() 按行读取 guest 物理内存；越界部分裁剪到屏幕内。
 */
static void quard_display_blend_overlay(QuardDisplayState *s,
                                        DisplaySurface *surface)
{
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

        address_space_read(&address_space_memory, src,
                           MEMTXATTRS_UNSPECIFIED, rowbuf, (x1 - x0) * bpp);
        quard_overlay_blend_row(s, dst, rowbuf, x1 - x0, bright);
    }
    g_free(rowbuf);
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
    int bright;

    surface = qemu_console_surface(s->con);

    /*
     * 面板关闭：不读帧缓冲，直接把当前 surface 填黑并刷给前端。
     * 必须放在 quard_display_valid() 检查之前：DPMS Off 时驱动会同时清
     * CTRL.ENABLE 与 POWER.PANEL_ON，此时 valid 为 false；若先检查 valid
     * 就会提前返回，surface 残留上一帧画面，screendump 抓到的不是黑屏。
     */
    if (!(s->power & QUARD_DISP_POWER_PANEL_ON)) {
        memset(surface_data(surface), 0,
               (size_t)surface_stride(surface) * surface_height(surface));
        dpy_gfx_update(s->con, 0, 0, surface_width(surface),
                       surface_height(surface));
        s->invalidate = false;
        return;
    }

    if (!quard_display_valid(s)) {
        return;
    }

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
    s->power = QUARD_DISP_POWER_PANEL_ON | (100u << 16); /* 默认面板开、背光 100 */
    s->ov_base = 0;
    s->ov_width = 0;
    s->ov_height = 0;
    s->ov_stride = 0;
    s->ov_format = 0;
    s->ov_pos_x = 0;
    s->ov_pos_y = 0;
    s->ov_alpha = 0xffff;
    s->ov_ctrl = 0;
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
    s->power = QUARD_DISP_POWER_PANEL_ON | (100u << 16); /* 默认面板开、背光 100 */
    s->ov_alpha = 0xffff;       /* 默认 overlay 不透明 */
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