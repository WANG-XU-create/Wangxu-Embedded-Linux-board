# Quard-Star Display 子系统设计（512MB 内存 + 1920×1080 DRM/KMS 驱动）

日期：2026-12-19
状态：待评审
范围：把 Quard-Star 系统内存从 128MB 升级到 512MB，新增 QEMU `quard-display`
显示控制器与 Linux DRM/KMS 驱动，支持 1920×1080 输出、vblank 中断与
page flip 完成事件；Buildroot 安装 libdrm + modetest 做用户态验证。

## 1. 目标

1. 系统内存 128MB → 512MB（QEMU、run.sh、两份 DTB、OpenSBI udomain 同步）。
2. QEMU 新增 `quard-display`（SysBusDevice）：MMIO 寄存器 + 帧定时器 +
   PLIC IRQ 16 + `GraphicHwOps` 显示表面刷新（`screendump` 可抓图）。
3. Linux 新增 DRM/KMS 驱动 `quard_display.ko`：
   - `drm_simple_display_pipe`（plane + crtc + encoder 合一）；
   - `drm_gem_dma_helper` 显存 + `drm_fbdev_dma_setup`（`/dev/fb0` + fbcon）；
   - `drm_vblank_init` + vblank 中断 + page flip 完成事件；
   - 固定模式 1920×1080@60 来自 DT `display-timings`。
4. Buildroot 安装 libdrm 及其测试程序（`modetest`），用 modetest 验证
   模式设置和 vsync page flip；用 QMP `screendump` 抓 PNG 验证画面。

## 2. 非目标

- 不做多平面、硬件光标、缩放、旋转、多 CRTC/多 connector。
- 不做 DPMS、热插拔、EDID、panel/bridge 框架；connector 固定 connected。
- 不做 DMA-buf exporter 自定义实现（`DRM_GEM_DMA_DRIVER_OPS` 自带 PRIME import）。
- 不做 QEMU 设备 vmstate 迁移。
- 不做逐像素时序模拟（前肩/同步/后肩只用于模式描述，QEMU 按帧定时器计数）。
- 不启用内核内置 `simpledrm`/`virtio-gpu`/`fb_simple` 等驱动。

## 3. DRM/KMS 框架视角

### 3.1 分层

```text
用户态                  libdrm / modetest
                            │ /dev/dri/card0 (ioctl)
                            ▼
drm core            drm_ioctl / atomic helpers
                    mode_config: plane/crtc/encoder/connector
                            │ drm_simple_display_pipe_funcs
                            ▼
quard_display.ko    platform_driver ("quard,display")
                    ├─ enable / disable / update / mode_valid
                    ├─ enable_vblank / disable_vblank / ISR
                    └─ GEM DMA + fbdev emulation
                            │ MMIO 0x10007000 + PLIC IRQ 16
                            ▼
QEMU quard-display  寄存器 + 帧定时器 + GraphicHwOps → DisplaySurface
```

### 3.2 KMS 对象

| 对象 | 作用 | 驱动中的实现 |
|---|---|---|
| plane | 图像源（framebuffer、位置、缩放） | simple pipe 内嵌主 plane，全屏、无缩放 |
| crtc | 扫描输出控制器（时序、使能） | simple pipe 内嵌 crtc |
| encoder | 输出接口适配 | simple pipe 的 encoder（`DRM_MODE_ENCODER_NONE`） |
| connector | 输出端口/面板（模式列表、连接状态） | 自建 connector，`DRM_MODE_CONNECTOR_DPI` |
| `drm_simple_display_pipe` | plane+crtc+encoder 三合一 | 驱动主体 |

### 3.3 atomic 流程

`modetest -s` / page flip 最终走：

```text
DRM_IOCTL_MODE_ATOMIC
  → drm_atomic_check()          mode_valid / connector / plane 检查
  → drm_atomic_commit()         commit_tail()
      commit_modeset_disables() → pipe->disable()
      commit_planes()           → pipe->update()   写 FB_BASE（+ arm vblank event）
      commit_modeset_enables()  → pipe->enable()   写 WIDTH/HEIGHT/STRIDE/FORMAT/CTRL
      commit_hw_done()
      wait_for_vblanks()        等 VSYNC（有 vblank 时不再 fake）
```

- `drm_vblank_init(drm, 1)` 后 `drm_dev_has_vblank()` 为真，core 不会 fake vblank；
- `update()` 中的 `crtc_state->event` 用 `drm_crtc_arm_vblank_event()` 绑定到下一次
  vblank；ISR 调 `drm_crtc_handle_vblank(&pipe->crtc)` 时由 core 发出
  `DRM_EVENT_FLIP_COMPLETE`；
- `enable()` 末尾 `drm_crtc_vblank_on()`，`disable()` 开头 `drm_crtc_vblank_off()`。

### 3.4 GEM 与 fbdev

- `DRM_GEM_DMA_DRIVER_OPS` + `DEFINE_DRM_GEM_DMA_FOPS` 提供 dumb buffer、mmap、
  PRIME import；
- GEM DMA 用 `dma_alloc_wc()` 分配，RISC-V 上 `ARCH_DMA_DEFAULT_COHERENT=y`，
  DMA 地址即物理地址，写入 `FB_BASE` 即可被 QEMU 访问；
- 无 CMA 时退化为 `alloc_pages_node()`，1920×1080×4（8.29MB）的连续页容易失败，
  因此打开 CMA（见第 7 节）；
- `drm_fbdev_dma_setup(&drm, 32)` 在 `drm_dev_register()` 之后调用，创建
  `/dev/fb0`，`CONFIG_FRAMEBUFFER_CONSOLE=y` 时 fbcon 把文字画到 fb0。

## 4. 内存升级 128MB → 512MB

### 4.1 需要修改的位置

| 位置 | 当前值 | 新值 |
|---|---|---|
| `qemu-8.0.0/hw/riscv/quard_star.c` `mc->default_ram_size` | `128 * MiB` | `512 * MiB` |
| `run.sh` `-m` | `128M` | `512M` |
| `output/opensbi/quard_star.dts` 的 `umem` order | `<27>`（128MB） | `<29>`（512MB） |
| `output/opensbi/quard_star_linux.dts` 的 `umem` order | `<27>` | `<29>` |
| 两份 DTS 的 `memory@80000000` reg | `<0x0 0x80000000 0x0 0x8000000>` | `<0x0 0x80000000 0x0 0x20000000>` |

说明：

- 固件 DTB 的 `memory` 节点供 U-Boot `fdtdec_setup_memory_banksize()` 获取
  `ram_size`，必须同步为 512MB；
- Linux DTB 的 `memory` 节点决定 Linux 可见物理内存；同样同步；
- `umem` 域 base `0x80000000`、order 29（2^29 = 512MB）正好对齐；
- OpenSBI/tdomain/BL1 中的 `tmem 0x86000000` 等地址不变，512MB 内存下仍有效；
- `u-boot-v2022.07/configs/quard-star_defconfig` 无需修改（内存大小来自 DT）。

### 4.2 预留计算

- 1920×1080 XRGB8888 单缓冲：1920 × 1080 × 4 = 8,294,400 字节 ≈ 7.9 MiB；
- fbdev 缓冲 1 个 + modetest 双缓冲 2 个 ≈ 24 MiB；
- CMA 预留 64 MiB（`CONFIG_CMA_SIZE_MBYTES=64`）足够，剩余约 440 MiB 给 rootfs/页缓存；
- CMA 由 `dma_contiguous_reserve()` 从物理内存顶部预留，避开 tmem 保留区。

## 5. QEMU 控制器 `quard-display`

新文件 `hw/display/quard_display.c`，`SysBusDevice`，类型名 `quard-display`，
MMIO 4KB @ `0x10007000`，PLIC 中断源 16。

### 5.1 寄存器（32 位访问，4 字节对齐）

| 偏移 | 名称 | 读写 | 语义 |
|---|---|---|---|
| `0x00` | ID | R | 固定 `0x51534450`（"QSDP"） |
| `0x04` | CTRL | RW | bit0 ENABLE |
| `0x08` | STATUS | R | bit0 VSYNC 脉冲（读清） |
| `0x0c` | WIDTH | RW | 可见宽度（像素） |
| `0x10` | HEIGHT | RW | 可见高度（像素） |
| `0x14` | STRIDE | RW | 行字节数 |
| `0x18` | FORMAT | RW | 0=XRGB8888（32bpp），1=RGB565（16bpp） |
| `0x1c` | FB_BASE | RW | 帧缓冲物理基址（32 位） |
| `0x20` | VSYNC_CNT | R | 累计帧计数（32 位回绕） |
| `0x24` | IRQ_STATUS | RW1C | bit0 VSYNC 中断挂起 |
| `0x28` | IRQ_ENABLE | RW | bit0 使能 VSYNC 中断 |

### 5.2 行为

- 写 `CTRL.ENABLE=1` 且 `WIDTH/HEIGHT/STRIDE/FB_BASE` 合法时启动帧定时器；
  `frame_period_us` 默认 16666（≈60Hz），可用 QOM 属性覆盖。
- 每次定时器到期：`STATUS |= VSYNC`，`VSYNC_CNT++`；若 `IRQ_ENABLE.bit0`，置
  `IRQ_STATUS.bit0` 并 `qemu_set_irq(irq, 1)`；若仍使能则重新 `timer_mod`。
- 写 `IRQ_STATUS`（W1C）清中断位并 `qemu_set_irq(irq, !!(irq_status & irq_enable))`。
- `CTRL.ENABLE=0`：停止定时器，清 `STATUS.VSYNC`。
- 寄存器上限：`WIDTH/HEIGHT <= 4096`；非法尺寸忽略写入或清零。
- `DeviceClass.reset` 清全部寄存器，停定时器。
- 读 `STATUS` 时清 `STATUS.VSYNC`（脉冲语义）。

### 5.3 显示输出（GraphicHwOps）

- `realize` 中 `sysbus_init_irq(&s->irq)`、`sysbus_init_mmio`、
  `s->con = graphic_console_init(dev, 0, &quard_display_ops, s)`。
- `invalidate` 回调：置 `invalidate = 1`，若已使能则 `qemu_console_resize(con, width, height)`。
- `gfx_update` 回调：
  - 未使能或 `FB_BASE == 0` 直接返回；
  - 若 surface 尺寸与 `WIDTH/HEIGHT` 不同：`qemu_console_resize()` 并置 `invalidate = 1`；
  - `framebuffer_update_memory_section(&s->fbsection, sysbus_address_space(sbd), FB_BASE, HEIGHT, STRIDE)`；
    注意 `FB_BASE` 是 guest 物理地址，与 DMA 地址一致；
  - `framebuffer_update_display(surface, &s->fbsection, WIDTH, HEIGHT, STRIDE, surface_stride(surface), 0, invalidate, fn, s, &first, &last)`；
  - `fn` 按 `FORMAT` 选：XRGB8888 用 `ldl_le_p` 取像素 + `rgb_to_pixel32`；
    RGB565 用 `lduw_le_p` + 位扩展 + `rgb_to_pixel32`；
  - 有行更新时 `dpy_gfx_update(con, 0, first, WIDTH, last - first + 1)`；清 `invalidate`。
- `screendump` 会触发 `graphic_hw_update()` → `gfx_update`，所以未开窗口也能抓图。

### 5.4 板级接入与构建

`hw/riscv/quard_star.c` 在 GPIO 之后：

```c
/* Display controller, 0x10007000, PLIC IRQ 16 */
sysbus_create_simple("quard-display", 0x10007000, qdev_get_gpio_in(plic, 16));
```

构建系统：

1. `hw/display/Kconfig`：

   ```text
   config QUARD_DISPLAY
       bool
       select FRAMEBUFFER
   ```

2. `hw/display/meson.build`：

   ```meson
   softmmu_ss.add(when: 'CONFIG_QUARD_DISPLAY', if_true: files('quard_display.c'))
   ```

3. `hw/riscv/Kconfig` 的 `config QUARD_STAR` 增加 `select QUARD_DISPLAY`。

`build/build.ninja` 的 `REGENERATE_BUILD` 依赖所有 Kconfig，`ninja` 自动重跑 meson。

## 6. 设备树

### 6.1 两份 DTS 共同修改（`quard_star.dts`、`quard_star_linux.dts`）

1. 内存节点改 512MB，`umem` order 改 29（见第 4.1 节）。

2. `chosen/opensbi-domains` 增加：

```dts
            display_mem: display_mem {
                compatible = "opensbi,domain,memregion";
                base = <0x0 0x10007000>;
                order = <12>;
                mmio;
                devices = <&display>;
            };
```

3. `udomain` 的 `regions` 增加 `<&display_mem 0x3f>,`。

4. `soc` 增加控制器与 1080p 时序：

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

时序为 CEA-861 1080p60：htotal = 1920+88+44+148 = 2200，vtotal =
1080+4+5+36 = 1125，148.5MHz / (2200×1125) ≈ 60Hz，与控制器默认帧周期一致。
`hsync-active`/`vsync-active` 为高有效（正极性）。

### 6.2 PMP/域

固件 DTB 的 `udomain` 必须包含 `display_mem`，否则 Linux 访问 `0x10007000`
会触发 access fault。

## 7. 内核配置

| 配置项 | 当前 | 改为 | 原因 |
|---|---|---|---|
| `CONFIG_DRM` | m | m | 不变 |
| `CONFIG_DRM_KMS_HELPER` | m | m | 已有 |
| `CONFIG_DRM_GEM_DMA_HELPER` | m | m | 已有，GEM DMA |
| `CONFIG_DRM_FBDEV_EMULATION` | y | y | 已有，fbdev 兼容层 |
| `CONFIG_FB` / `CONFIG_FRAMEBUFFER_CONSOLE` | y | y | 已有 |
| `CONFIG_CMA` | 未开 | y | 连续物理内存 |
| `CONFIG_DMA_CMA` | 未开 | y | 让 `drm_gem_dma` 走 CMA |
| `CONFIG_CMA_SIZE_MBYTES` | 16（默认） | 64 | 1080p 多缓冲足够 |
| `CONFIG_CMA_SIZE_SEL_MBYTES` | 默认 | 默认 | 按 MB 计算 |

`CONFIG_COMPACTION=y`、`CONFIG_MIGRATION=y`、`CONFIG_HAVE_DMA_CONTIGUOUS=y`
（RISC-V `select ... if MMU`）已满足；`arch/riscv/mm/init.c` 已调用
`dma_contiguous_reserve(dma32_phys_limit)`。

修改后需要重新编译 `Image` 并写入 pflash `0x400000`（按 `ROOTFS_UPDATE.md`
5.1 节）。检查 `image_size` 结束地址必须小于 `0x82000000`，且 Image 文件大小
不超过 `boot.cmd` 的 `kernel_size = 0x1500000`（21MB）；当前 19.9MB，有约 1MB
余量，重新编译后需核对。

## 8. Linux DRM 驱动 `drivers/quard_display/`

### 8.1 文件

- `drivers/quard_display/Makefile`（外部模块模板，`obj-m := quard_display.o`）；
- `drivers/quard_display/quard_display.c`。

### 8.2 结构

```c
struct quard_display {
    struct drm_device drm;
    void __iomem *base;
    int irq;
    struct drm_simple_display_pipe pipe;
    struct drm_connector connector;
    struct drm_display_mode mode;
    bool enabled;
};
```

支持的像素格式（`dev->mode_config.preferred_depth = 32`，fbdev 用 32bpp）：

```c
static const u32 quard_display_formats[] = {
    DRM_FORMAT_XRGB8888,
    DRM_FORMAT_RGB565,
};
```

### 8.3 `drm_simple_display_pipe_funcs`

| 回调 | 动作 |
|---|---|
| `mode_valid(pipe, mode)` | 只接受与 `priv->mode` 宽高一致的模式（固定面板），返回 `MODE_OK` / `MODE_NOMODE` |
| `enable(pipe, crtc_state, plane_state)` | `WIDTH = mode->hdisplay`、`HEIGHT = mode->vdisplay`、`STRIDE = plane_state->fb->pitches[0]`、`FORMAT = 0`；`IRQ_ENABLE = 1`；`CTRL = ENABLE`；`priv->enabled = true`；`drm_crtc_vblank_on(&pipe->crtc)` |
| `disable(pipe)` | `drm_crtc_vblank_off(&pipe->crtc)`；`CTRL = 0`；`IRQ_ENABLE = 0`；`priv->enabled = false` |
| `update(pipe, old_state)` | 取 `plane_state->fb`（非空时）的 `drm_fb_dma_get_gem_obj(fb, 0)->dma_addr` 写 `FB_BASE`；若 `crtc_state->event` 非空：`crtc->state->event = NULL`，在 `event_lock` 下 `crtc->state->active && drm_crtc_vblank_get(crtc) == 0` 则 `drm_crtc_arm_vblank_event()`，否则 `drm_crtc_send_vblank_event()` |
| `enable_vblank(pipe)` | `IRQ_ENABLE = 1` |
| `disable_vblank(pipe)` | `IRQ_ENABLE = 0`（不清 `CTRL.ENABLE`） |

`update` 与 `enable` 中要把 `plane_state->fb->format->format` 映射到 `FORMAT`
寄存器（XRGB8888→0，RGB565→1）；若 fb 为空则跳过。

### 8.4 connector

- `drmm_connector_init(drm, &priv->connector, &quard_connector_funcs, DRM_MODE_CONNECTOR_DPI, NULL)`；
- `connector_funcs`：
  - `.reset = drm_atomic_helper_connector_reset`
  - `.fill_modes = drm_helper_probe_single_connector_modes`
  - `.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state`
  - `.atomic_destroy_state = drm_atomic_helper_connector_destroy_state`
  - 不设 `.destroy`（`drmm_connector_init` 托管清理，设了会 WARN）
- `connector_helper_funcs.get_modes`：`drm_mode_duplicate(drm, &priv->mode)`，
  `drm_mode_probed_add(connector, mode)`，返回 1。
- 不设 `detect`：`drm_helper_probe_single_connector_modes()` 默认视为
  `connector_status_connected`。

### 8.5 probe 顺序

```c
priv = devm_drm_dev_alloc(&pdev->dev, &quard_display_driver, struct quard_display, drm);
priv->base = devm_platform_ioremap_resource(pdev, 0);
priv->irq = platform_get_irq(pdev, 0);
ret = of_get_drm_display_mode(pdev->dev.of_node, &priv->mode, NULL, OF_USE_NATIVE_MODE);
drmm_mode_config_init(drm);
drm->mode_config.min_width = 0;  max_width = 1920;
drm->mode_config.min_height = 0; max_height = 1080;
drm->mode_config.preferred_depth = 32;
drm->mode_config.funcs = &quard_mode_config_funcs; /* fb_create=drm_gem_fb_create,
    atomic_check=drm_atomic_helper_check, atomic_commit=drm_atomic_helper_commit */
drmm_connector_init(...);
drm_connector_helper_add(...);
drm_simple_display_pipe_init(drm, &priv->pipe, &quard_pipe_funcs,
                             quard_display_formats, ARRAY_SIZE(...), NULL,
                             &priv->connector);
drm_vblank_init(drm, 1);
drm_mode_config_reset(drm);
devm_request_irq(&pdev->dev, priv->irq, quard_display_irq, 0, "quard-display", priv);
drm_dev_register(drm, 0);
drm_kms_helper_poll_init(drm);
drm_fbdev_dma_setup(drm, 32);
```

`quard_display_driver`：

```c
static const struct drm_driver quard_display_driver = {
    .driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC,
    .name = "quard-display",
    .desc = "Quard-Star Display Controller",
    .major = 1, .minor = 0, .patchlevel = 0,
    .fops = &quard_display_fops,
    DRM_GEM_DMA_DRIVER_OPS,
};
```

`remove`：`drm_dev_unregister(drm); drm_kms_helper_poll_fini(drm); drm_atomic_helper_shutdown(drm);`。

`dma_set_mask_and_coherent(DMA_BIT_MASK(32))`（FB_BASE 是 32 位寄存器，512MB
物理内存在范围内；RISC-V 默认 coherent）。

### 8.6 中断

```c
static irqreturn_t quard_display_irq(int irq, void *data)
{
    struct quard_display *priv = data;
    u32 status = readl(priv->base + QUARD_DISP_IRQ_STATUS);

    if (!(status & QUARD_DISP_IRQ_VSYNC))
        return IRQ_NONE;
    writel(status, priv->base + QUARD_DISP_IRQ_STATUS);   /* W1C */
    drm_crtc_handle_vblank(&priv->pipe.crtc);
    return IRQ_HANDLED;
}
```

## 9. 构建与 rootfs 集成

### 9.1 步骤概览

1. **QEMU**：内存 512MB + 新增 `hw/display/quard_display.c` + 3 处构建文件 →
   `ninja && ninja install`。
2. **DTB**：两份 DTS（内存 512MB、umem order 29、display 节点）→ `dtc` →
   写入 `fw_uboot.bin` 偏移 `0x81000`（固件）和 `0x86000`（Linux）。
3. **内核**：打开 CMA 配置 → `make Image` + `make modules`；写入 pflash
   `0x400000`（Image）并按 `ROOTFS_UPDATE.md` 5.1 核对 `image_size`。
4. **外部模块**：`cd drivers/quard_display && make`。
5. **Buildroot**：
   - `BR2_PACKAGE_LIBDRM=y`、`BR2_PACKAGE_LIBDRM_INSTALL_TESTS=y`
     （自动选中 `BR2_PACKAGE_LIBPTHREAD_STUBS=y`）；`make olddefconfig` 后确认；
   - libdrm 2.4.120 与 libpthread-stubs 0.5 不在 `dl/`，Buildroot 会联网下载
     （当前环境可联网）；若下载失败，手工放到
     `dl/libdrm/libdrm-2.4.120.tar.xz` 和 `dl/libpthread-stubs/libpthread-stubs-0.5.tar.xz`；
   - overlay 放入内核 DRM 模块、`quard_display.ko`；
   - `make -j$(nproc)` → 替换 `output/rootfs.ext4`。
6. **加载顺序**（`depmod` 后 `modprobe` 自动处理依赖）：

   ```sh
   depmod
   modprobe i2c_core          # 已在 /lib/modules
   modprobe backlight
   modprobe drm_panel_orientation_quirks
   modprobe drm
   modprobe drm_kms_helper
   modprobe drm_dma_helper
   modprobe quard_display
   ```

### 9.2 rootfs 需要的内置模块

| 模块 | 来源 | overlay 目标 |
|---|---|---|
| `i2c-core.ko` | 上轮已放 | `lib/modules/6.6.164/kernel/drivers/i2c/` |
| `backlight.ko` | `linux/drivers/video/backlight/` | `.../kernel/drivers/video/backlight/` |
| `drm_panel_orientation_quirks.ko` | `linux/drivers/gpu/drm/` | `.../kernel/drivers/gpu/drm/` |
| `drm.ko` | `linux/drivers/gpu/drm/` | 同上 |
| `drm_kms_helper.ko` | `linux/drivers/gpu/drm/` | 同上 |
| `drm_dma_helper.ko` | `linux/drivers/gpu/drm/` | 同上 |
| `quard_display.ko` | `drivers/quard_display/` | `.../extra/` |

`drm.ko` 依赖 `backlight`、`drm_panel_orientation_quirks`、`i2c-core`；
`drm_kms_helper.ko` 依赖 `drm`、`i2c-core`；`drm_dma_helper.ko` 依赖 `drm`、
`drm_kms_helper`。

### 9.3 modetest

libdrm 2.4.120 的 `modetest` 在 `BR2_PACKAGE_LIBDRM_INSTALL_TESTS=y` 时安装到
`/usr/bin/modetest`；`-Dcairo-tests=disabled` 不阻塞 modetest（cairo 为可选）。

常用命令：

```sh
modetest -M quard-display                 # 列出 connectors / CRTCs / planes
modetest -M quard-display -p              # 列出 CRTC/plane 拓扑
modetest -M quard-display -s 32@31:1920x1080   # 按实际 ID 设置模式
modetest -M quard-display -s 32@31:1920x1080 -v  # vsync page flip（按回车退出）
```

（connector/crtc ID 以第一次 `modetest -M quard-display` 输出为准；模式名
`1920x1080` 来自 connector 的唯一 mode。）

## 10. 验证清单

| # | 命令/操作 | 通过标准 |
|---|---|---|
| 1 | 启动后 `cat /proc/meminfo \| head -1` | `MemTotal` ≈ 512MB（约 440–490MB，扣除 CMA/内核） |
| 2 | `lsmod` / `dmesg` | `quard-display 10007000.display` 注册成功，无 oops |
| 3 | `ls /dev/dri/` | 出现 `card0`（及 `renderD128`） |
| 4 | `ls /dev/fb0`、`cat /sys/class/graphics/fb0/virtual_size` | `1920,1080` |
| 5 | `cat /sys/class/drm/card0-DPI-1/modes` | `1920x1080` |
| 6 | `cat /sys/class/drm/card0-DPI-1/status` | `connected` |
| 7 | `modetest -M quard-display` | 列出 1 connector、1 CRTC、1 primary plane、1 encoder |
| 8 | `modetest -M quard-display -s <conn>@<crtc>:1920x1080` | 无报错，进入等待 stdin；QMP screendump 看到 SMPTE 彩条 1920×1080 |
| 9 | 同上加 `-v` | 串口持续打印 `freq: ~60.xx Hz`；按回车退出 |
| 10 | QMP `screendump` 抓 PNG | 文件为 1920×1080 PNG，内容与颜色条/色块一致 |
| 11 | fbcon | 串口之外的 fbcon 文本（如 `dmesg` 输出）出现在 screendump 中 |
| 12 | `/sys/kernel/debug/dri/0/state`（可选） | CRTC active、connector 1920x1080 |

QMP 抓图（host 侧）：

```sh
# run.sh 临时加 -qmp unix:/tmp/quard-qmp.sock,server=on,wait=off
python3 - <<'EOF'
import socket
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect('/tmp/quard-qmp.sock')
f = s.makefile('rwb')
f.readline()
f.write(b'{"execute":"qmp_capabilities"}\n'); f.flush(); f.readline()
f.write(b'{"execute":"screendump","arguments":{"filename":"/tmp/fb.png","format":"png"}}\n')
f.flush(); print(f.readline())
EOF
file /tmp/fb.png   # 1920 x 1080
```

`-display none` 下仍存在默认图形 console，`screendump` 走
`qemu_console_lookup_by_index(0)`，dump 我们的 `graphic_console_init` console。

## 11. 风险与限制

1. **CMA 未开/不够**：`drm_gem_dma_dumb_create` 返回 `-ENOMEM`；已设计 64MB CMA。
2. **Image 变大**：CMA 配置使 Image 略增；必须确认结束地址 `< 0x82000000` 且文件
   `< 0x1500000`（21MB）。
3. **DRM 模块依赖**：缺 `backlight.ko`/`drm_panel_orientation_quirks.ko`/`i2c-core.ko`
   会导致 `modprobe drm` 失败；overlay 必须齐全并 `depmod`。
4. **PMP 域**：固件 DTB 的 `udomain` 必须含 `display_mem`。
5. **中断 16**：ISR 必须 W1C 清 `IRQ_STATUS`，否则中断风暴。
6. **screendump 与刷新**：`gfx_update` 每次按当前寄存器重读 guest 内存；不能依赖
   dirty 位之外的状态。
7. **QEMU TCG 性能**：1080p 每帧刷新 8MB 像素，软件渲染下帧率可能低于 60Hz；
   vblank 定时器仍按 16.666ms 推进，modetest 频率显示可能偏低于 60（属性能限制）。
8. **libdrm 联网下载**：若构建环境无法下载，需要提前准备 tar.xz 放入 `dl/`。

## 12. 后续扩展

- 增加多分辨率时序或从 DT 读取多个 timing；
- DPMS/blank 寄存器、背光、多平面；
- 把驱动内置进内核树（`drivers/gpu/drm/quard/`）并用 Kconfig 管理；
- 补 QEMU `vmstate` 支持。
