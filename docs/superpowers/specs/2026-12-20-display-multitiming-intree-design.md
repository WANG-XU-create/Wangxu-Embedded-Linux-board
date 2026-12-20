# Quard-Star Display 多 timing + 驱动移入内核树设计

日期：2026-12-20
状态：已确认
范围：把 `quard-display` 从单模式改为从 DT `display-timings` 读取多个分辨率模式；
把驱动从外部模块移入 `linux/linux-6.6.164/drivers/gpu/drm/quard/`，以 `bool`
（内置进内核）形式编译，并把 `CONFIG_DRM` 改为 `y`。

## 1. 目标

1. DT 提供 5 个标准时序（1920×1080@60 为 native，另含 1280×720、1024×768、
   800×600、640×480），connector 向用户态暴露全部 5 个模式；
2. 驱动内核树内建：`drivers/gpu/drm/quard/{Kconfig,Makefile,quard_display.c}`，
   Kconfig 为 `bool DRM_QUARD`，`depends on DRM=y`；
3. `CONFIG_DRM=y`（DRM core 与 KMS/GEM DMA helper 编入 Image），
   `CONFIG_DRM_QUARD=y`；`quard_display` 启动时自动 probe，不再 `modprobe`；
4. `modetest -M quard-display -s <conn>@<crtc>:<WxH>` 可切换任意一档模式，
   vblank/page flip 正常；
5. 清理 rootfs overlay 中不再需要的 DRM 模块与 `i2c-core.ko`（`DRM select I2C`
   使 `CONFIG_I2C=y`，i2c-core 内置）；`S99quard-modules` 只保留
   `i2c_dev`、`quard_i2c`、`quard_eeprom`。

## 2. 非目标

- QEMU 控制器不增加时序寄存器；帧定时器仍固定 ~60Hz（5 档均为 ~60Hz）。
- 不实现 DPMS/背光/多平面/热插拔。
- 不把 `i2c-dev` 改为内置（`I2C_CHARDEV` 保持 `m`）。
- 不改动 QEMU 侧代码与寄存器布局。

## 3. 5 档时序（两份 DTS 同步）

| timing | 时钟 | hactive | hfp | hsync | hbp | htotal | vactive | vfp | vsync | vbp | vtotal | 极性 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| timing0 1920x1080@60（native） | 148.5MHz | 1920 | 88 | 44 | 148 | 2200 | 1080 | 4 | 5 | 36 | 1125 | 正/正 |
| timing1 1280x720@60 | 74.25MHz | 1280 | 110 | 40 | 220 | 1650 | 720 | 5 | 5 | 20 | 750 | 正/正 |
| timing2 1024x768@60 | 65.0MHz | 1024 | 24 | 136 | 160 | 1344 | 768 | 3 | 6 | 29 | 806 | 负/负 |
| timing3 800x600@60 | 40.0MHz | 800 | 40 | 128 | 88 | 1056 | 600 | 1 | 4 | 23 | 628 | 正/正 |
| timing4 640x480@60 | 25.175MHz | 640 | 16 | 96 | 48 | 800 | 480 | 10 | 2 | 33 | 525 | 负/负 |

`display-timings` 下 `native-mode = <&timing0>`。每个 timing 节点包含
`clock-frequency`、`hactive`、`vactive`、`hfront-porch`、`hsync-len`、
`hback-porch`、`vfront-porch`、`vsync-len`、`vback-porch`、
`hsync-active`、`vsync-active`、`de-active`、`pixelclk-active`。

## 4. 驱动框架（多 timing）

```text
DT display-timings
  → of_get_display_timings()            解析 num_timings / native_mode / 各项
  → videomode_from_timings(i)           每项转 struct videomode
  → drm_display_mode_from_videomode()   转 struct drm_display_mode
  → priv->modes[]                       驱动内保存全部模式
       ├─ connector get_modes()         逐个 drm_mode_duplicate + drm_mode_probed_add
       ├─ mode_valid()                  逐个 drm_mode_equal() 校验
       └─ enable()                      用 crtc_state->adjusted_mode 配寄存器
```

`struct quard_display` 变化：

```c
struct quard_display {
    struct drm_device drm;
    void __iomem *base;
    int irq;
    struct drm_simple_display_pipe pipe;
    struct drm_connector connector;
    struct drm_display_mode *modes;   /* 从 DT 解析的全部模式 */
    unsigned int num_modes;
    unsigned int native_mode;         /* 首选模式下标 */
    bool enabled;
};
```

## 5. 内核树接入

| 文件 | 改动 |
|---|---|
| `drivers/gpu/drm/quard/Kconfig` | 新增：`config DRM_QUARD`、`bool`、`depends on DRM=y`、`depends on OF`、`select DRM_KMS_HELPER`、`select DRM_GEM_DMA_HELPER`、`select VIDEOMODE_HELPERS` |
| `drivers/gpu/drm/quard/Makefile` | 新增：`obj-$(CONFIG_DRM_QUARD) += quard_display.o` |
| `drivers/gpu/drm/quard/quard_display.c` | 新增：从外部模块搬入，改为多模式 + `builtin_platform_driver()` |
| `drivers/gpu/drm/Kconfig` | 增加 `source "drivers/gpu/drm/quard/Kconfig"` |
| `drivers/gpu/drm/Makefile` | 增加 `obj-$(CONFIG_DRM_QUARD) += quard/` |

## 6. 内核配置变化

| 配置 | 变化 |
|---|---|
| `CONFIG_DRM` | `m` → `y` |
| `CONFIG_DRM_QUARD` | 新增 `y` |
| `CONFIG_DRM_KMS_HELPER` | 随 `DRM=y` 变为 `y` |
| `CONFIG_DRM_GEM_DMA_HELPER` | 由 `DRM_QUARD` select，变为 `y` |
| `CONFIG_DRM_PANEL_ORIENTATION_QUIRKS` | 由 `DRM` select，变为 `y` |
| `CONFIG_I2C` | `m` → `y`（`DRM` 的 `select I2C` 副作用；i2c-core 内置） |
| `CONFIG_I2C_CHARDEV` | 保持 `m`（`i2c-dev.ko` 仍为模块，依赖内置 i2c-core） |
| `CONFIG_DRM_FBDEV_EMULATION` | 保持 `y` |
| `CONFIG_CMA`/`DMA_CMA`/`CMA_SIZE_MBYTES=64` | 保持 |
| `CONFIG_VIDEOMODE_HELPERS` | 保持 `y` |

## 7. rootfs 与模块加载调整

- overlay 删除：`drm.ko`、`drm_kms_helper.ko`、`drm_dma_helper.ko`、
  `drm_panel_orientation_quirks.ko`、`i2c-core.ko`、`quard_display.ko`；
- overlay 保留：`i2c-dev.ko`（`kernel/drivers/i2c/`）、`quard_i2c.ko`、
  `quard_eeprom.ko`（`extra/`）；
- `S99quard-modules` 的 start 列表改为 `i2c_dev quard_i2c quard_eeprom`，
  stop 列表反向；
- `quard_display` 内置，启动后自动 probe，`dmesg` 不再出现
  `loading out-of-tree module taints kernel`；
- 旧目录 `drivers/quard_display/` 删除，避免双份代码。

## 8. 验证清单

| # | 检查 | 通过标准 |
|---|---|---|
| 1 | `cat /sys/class/drm/card0-DPI-1/modes` | 出现 5 个模式：`1920x1080`、`1280x720`、`1024x768`、`800x600`、`640x480` |
| 2 | `modetest -M quard-display` | connector 模式列表含上述 5 项，1920x1080 为首选 |
| 3 | `modetest -M quard-display -s 32@31:1280x720` | 无报错；QMP `screendump` PNG 为 1280×720 |
| 4 | 依次切 `1024x768`、`800x600`、`640x480` | 每次 screendump 尺寸对应变化 |
| 5 | `modetest -M quard-display -s 32@31:1920x1080 -v` | `freq:` 行持续打印，page flip 正常 |
| 6 | `dmesg \| grep quard` | `Quard-Star display ... registered`，无 out-of-tree taint 行 |
| 7 | `lsmod` | 不再有 `drm`/`drm_kms_helper`/`drm_dma_helper`/`drm_panel_orientation_quirks`/`i2c_core`；有 `i2c_dev`、`quard_i2c`、`quard_eeprom` |
| 8 | `modetest -M quard-display -s <conn>@<crtc>:640x480@XR24` 后检查 `/sys/class/graphics/fb0/virtual_size`（可选） | 仍正常 |

## 9. 风险

1. Image 变大：当前 ~19.9MB，DRM 内置约增加 1MB，需核对文件 < 21MB 且
   `0x80200000 + image_size < 0x82000000`；若超出，调整 `boot.cmd` 的
   `kernel_size`（同时确保 pflash 槽 21MB 内）或裁剪无用 DRM 模块配置。
2. `i2c-core.ko` 不再生成：overlay 与 S99 脚本必须一起改，否则 `modprobe i2c_core`
   报失。
3. `drm_panel.c` 的 backlight 调用在 `BACKLIGHT_CLASS_DEVICE=m` 时由
   `IS_REACHABLE` 屏蔽，DRM 内置可正常编译；若出现链接错误检查该宏状态。
4. `drm_mode_equal()` 要求时序、时钟、极性完全一致；modetest 取的是 connector
   报告的模式，所以不会误判；若手工用自定义模式名 `1280x720@XR24` 应匹配 timing1。
5. 删除 overlay 旧模块后需重建 rootfs 并替换 `output/rootfs.ext4`。
