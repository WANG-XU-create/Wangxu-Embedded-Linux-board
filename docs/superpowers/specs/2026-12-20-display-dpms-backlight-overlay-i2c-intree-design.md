# Quard-Star Display 深入设计（DPMS/背光 + overlay 多平面 + I2C/EEPROM 内置）

日期：2026-12-20
状态：已确认
范围：在 `quard-display` 控制器上增加 POWER（面板开关 + 背光亮度）和 overlay plane
（ARGB8888 alpha 混合）；Linux 驱动增加 backlight 子系统设备与 DRM overlay plane；
把 `quard_i2c`/`quard_eeprom` 迁入内核树以 `bool` 内置，消除 out-of-tree taint。

## 1. 目标

1. QEMU `quard-display` 新增寄存器：
   - `0x2c POWER`：bit0 PANEL_ON，bit[23:16] BACKLIGHT（0..100）；
   - `0x30..0x50` overlay 寄存器：OV_BASE/OV_WIDTH/OV_HEIGHT/OV_STRIDE/OV_FORMAT/
     OV_POS_X/OV_POS_Y/OV_ALPHA/OV_CTRL。
2. Linux DRM 驱动：
   - backlight 设备 `/sys/class/backlight/quard-display/brightness`（0..100），
     通过 `devm_backlight_device_register()` 注册，`update_status` 写 `POWER`；
   - DPMS 使用 DRM 标准 connector `DPMS` 属性（core 映射到 CRTC ACTIVE →
     `enable()/disable()`），`POWER.PANEL_ON` 随 `enable/disable` 置位/清零；
   - 新增 1 个 `DRM_PLANE_TYPE_OVERLAY` plane，支持 `DRM_FORMAT_ARGB8888`、
     `DRM_FORMAT_XRGB8888`，带 `alpha` 属性与 immutable `zpos=1`（primary `zpos=0`）。
3. QEMU overlay 绘制：主平面后按 OV_POS/尺寸把 overlay 像素以
   `effective_alpha = pixel_alpha * OV_ALPHA` 与主平面混合；POWER.PANEL_ON=0
   时整屏填黑；BACKLIGHT<100 时按比例压暗所有像素。
4. `quard_i2c` → `drivers/i2c/busses/i2c-quard.c`（`CONFIG_I2C_QUARD=y`，`builtin_platform_driver`）；
   `quard_eeprom` → `drivers/misc/eeprom/quard_eeprom.c`（`CONFIG_EEPROM_QUARD=y`，`builtin_i2c_driver`）；
   删除外部模块目录与 overlay `.ko`；`S99quard-modules` 只剩 `i2c_dev`。
5. 验证：backlight sysfs 调亮度、DPMS 关/开屏、modetest overlay + alpha、I2C/EEPROM
   功能不变、`lsmod` 仅剩 `i2c_dev`、无 taint。

## 2. 非目标

- 不做 cursor plane（无硬件光标）。
- 不做 overlay 缩放/旋转/负坐标（`can_position=true` 但 QEMU 裁剪越界部分）。
- 不做 backlight 的 fb blank 联动以外的高级策略。
- 不把 `i2c-dev` 改为内置（保持 `CONFIG_I2C_CHARDEV=m`）。
- 不改 QEMU 帧定时器/时序寄存器。

## 3. QEMU 寄存器扩展（`hw/display/quard_display.c`）

| 偏移 | 名称 | 读写 | 语义 |
|---|---|---|---|
| `0x2c` | POWER | RW | bit0 PANEL_ON；bit[23:16] BACKLIGHT 0..100（默认 100） |
| `0x30` | OV_BASE | RW | overlay 帧缓冲物理基址（32 位） |
| `0x34` | OV_WIDTH | RW | overlay 宽度（像素，上限 4096） |
| `0x38` | OV_HEIGHT | RW | overlay 高度（像素，上限 4096） |
| `0x3c` | OV_STRIDE | RW | overlay 行字节数 |
| `0x40` | OV_FORMAT | RW | 0=ARGB8888，1=XRGB8888，2=RGB565 |
| `0x44` | OV_POS_X | RW | overlay 左上角 X |
| `0x48` | OV_POS_Y | RW | overlay 左上角 Y |
| `0x4c` | OV_ALPHA | RW | 全局 alpha 0..0xffff（默认 0xffff） |
| `0x50` | OV_CTRL | RW | bit0 ENABLE |

行为：

- `POWER` 写入时限制 BACKLIGHT <= 100，默认 100；
- `OV_CTRL.ENABLE=1` 且 OV_WIDTH/HEIGHT/BASE/STRIDE/FORMAT 合法时，`gfx_update`
  在主平面绘制后叠加 overlay；
- `PANEL_ON=0`：`gfx_update` 把 surface 全填黑（`memset(surface_data, 0, ...)`）
  并 `dpy_gfx_update`，返回；
- `BACKLIGHT`：在写 surface 像素时按 `brightness/100` 缩放 RGB（100 时跳过，避免
  无谓开销）；
- overlay 像素读取用 `address_space_read(sysbus_address_space(sbd), base + y*stride, MEMTXATTRS_UNSPECIFIED, rowbuf, w*bpp)`；
  支持越界裁剪（dst 矩形与 surface 相交部分）；
- `reset` 清空新寄存器（`backlight=100`、`ov_alpha=0xffff`、overlay 全 0、`panel_on=0`）。

## 4. Linux 驱动扩展（`drivers/gpu/drm/quard/quard_display.c`）

### 4.1 `struct quard_display` 新增字段

```c
struct backlight_device *bl;    /* backlight 子系统设备 */
int brightness;                 /* 当前背光 0..100 */
struct drm_plane overlay;       /* overlay plane */
```

### 4.2 POWER / backlight / DPMS

- `quard_bl_update_status(struct backlight_device *bd)`：
  - `priv->brightness = backlight_get_brightness(bd)`；
  - 若 `priv->enabled`，写 `POWER = PANEL_ON | (brightness << 16)`，否则写 0；
  - 返回 0。
- `quard_bl_ops = { .options = BL_CORE_SUSPENDRESUME, .update_status = quard_bl_update_status }`。
- probe 中：
  ```c
  struct backlight_properties props = {
      .type = BACKLIGHT_RAW,
      .max_brightness = 100,
      .brightness = 100,
  };
  priv->brightness = 100;
  priv->bl = devm_backlight_device_register(&pdev->dev, "quard-display",
              &pdev->dev, priv, &quard_bl_ops, &props);
  ```
  `IS_ERR(priv->bl)` 时打印警告并继续（不致命，便于调试）。
- `enable()` 末尾写 `POWER = PANEL_ON | (priv->brightness << 16)`；
- `disable()` 中写 `POWER = 0`；
- DPMS 不写自定义 `.dpms` 回调：DRM core 对 atomic 驱动把 connector DPMS
  On/Off 映射为 CRTC ACTIVE，进而调用 `enable()/disable()`；fbdev blank 也走
  `drm_fb_helper_blank` → `drm_client_modeset_dpms` → CRTC inactive。

### 4.3 overlay plane

- 格式数组：
  ```c
  static const u32 quard_overlay_formats[] = {
      DRM_FORMAT_ARGB8888,
      DRM_FORMAT_XRGB8888,
  };
  ```
- `quard_overlay_plane_funcs`：
  `.update_plane = drm_atomic_helper_update_plane`、
  `.disable_plane = drm_atomic_helper_disable_plane`、
  `.destroy = drm_plane_cleanup`、
  `.reset = drm_atomic_helper_plane_reset`、
  `.atomic_duplicate_state = drm_atomic_helper_plane_duplicate_state`、
  `.atomic_destroy_state = drm_atomic_helper_plane_destroy_state`。
- `quard_overlay_helper_funcs`：
  - `.atomic_check`：`drm_atomic_helper_check_plane_state(plane_state, crtc_state, DRM_PLANE_NO_SCALING, DRM_PLANE_NO_SCALING, true, true)`；
  - `.atomic_update`：
    - `fb = state->fb`；为空直接返回；
    - 取 `addr = drm_fb_dma_get_gem_addr(fb, state, 0)`；
    - 写 `OV_BASE = lower_32_bits(addr)`、`OV_WIDTH = drm_rect_width(&state->dst)`、
      `OV_HEIGHT = drm_rect_height(&state->dst)`、`OV_STRIDE = fb->pitches[0]`、
      `OV_FORMAT = (fb->format->format == DRM_FORMAT_ARGB8888) ? 0 : 1`、
      `OV_POS_X = state->dst.x1`、`OV_POS_Y = state->dst.y1`、
      `OV_ALPHA = state->alpha`、`OV_CTRL = OV_ENABLE`；
  - `.atomic_disable`：写 `OV_CTRL = 0`。
  - 不设 `prepare_fb`/`cleanup_fb`（GEM 驱动由 core 自动调用 `drm_gem_plane_helper_prepare_fb`）。
- probe 中在 `drm_simple_display_pipe_init()` 之后、`drm_vblank_init()` 之前：

  ```c
  /* overlay plane 直接内嵌在 quard_display 中，用非托管 init 注册 */
  ret = drm_universal_plane_init(drm, &priv->overlay,
                                 drm_crtc_mask(&priv->pipe.crtc),
                                 &quard_overlay_plane_funcs,
                                 quard_overlay_formats,
                                 ARRAY_SIZE(quard_overlay_formats),
                                 NULL, DRM_PLANE_TYPE_OVERLAY, "overlay");
  if (ret)
      return ret;
  drm_plane_helper_add(&priv->overlay, &quard_overlay_helper_funcs);
  drm_plane_create_alpha_property(&priv->overlay);
  drm_plane_create_zpos_immutable_property(&priv->overlay, 1);
  drm_plane_create_zpos_immutable_property(&priv->pipe.plane, 0);
  ```

  说明：`drmm_universal_plane_alloc()` 会额外分配容器结构，不适合已经内嵌在
  `struct quard_display` 里的 `overlay` 成员；因此用 `drm_universal_plane_init()`
  并设置 `.destroy = drm_plane_cleanup`。`drmm_mode_config_init()` 注册的
  `drm_mode_config_cleanup` 会遍历 `plane_list` 调用 `plane->funcs->destroy(plane)`，
  完成清理，无需在 `remove` 里手动调用。

## 5. I2C / EEPROM 迁入内核树

| 文件 | 说明 |
|---|---|
| `drivers/i2c/busses/i2c-quard.c` | 原 `drivers/quard_i2c/quard_i2c.c`；`builtin_platform_driver()`；中文注释 |
| `drivers/i2c/busses/Kconfig` | `config I2C_QUARD`：`bool "Quard-Star I2C controller"`，`depends on OF` |
| `drivers/i2c/busses/Makefile` | `obj-$(CONFIG_I2C_QUARD) += i2c-quard.o` |
| `drivers/misc/eeprom/quard_eeprom.c` | 原 `drivers/quard_eeprom/quard_eeprom.c`；`builtin_i2c_driver()`；中文注释 |
| `drivers/misc/eeprom/Kconfig` | `config EEPROM_QUARD`：`bool "Quard-Star 24C02 EEPROM client"`，`depends on I2C && SYSFS` |
| `drivers/misc/eeprom/Makefile` | `obj-$(CONFIG_EEPROM_QUARD) += quard_eeprom.o` |

删除：`drivers/quard_i2c/`、`drivers/quard_eeprom/` 目录；overlay 中
`extra/quard_i2c.ko`、`extra/quard_eeprom.ko`；`S99quard-modules` 只保留 `i2c_dev`。

## 6. 内核配置与 rootfs

| 配置 | 变化 |
|---|---|
| `CONFIG_DRM_QUARD` | 增加 `select BACKLIGHT_CLASS_DEVICE` |
| `CONFIG_BACKLIGHT_CLASS_DEVICE` | `m` → `y`（被 select） |
| `CONFIG_I2C_QUARD` | 新增 `y` |
| `CONFIG_EEPROM_QUARD` | 新增 `y` |
| `CONFIG_I2C_CHARDEV` | 保持 `m` |

overlay：删除 `backlight.ko`、`quard_i2c.ko`、`quard_eeprom.ko`；保留 `i2c-dev.ko`、
`/root/quard_gpio.ko`、`/root/quard_scratch.ko`。重建前 `rm -rf output/target/lib/modules`。
Image 重编并核对大小后写入 pflash `0x400000`。

## 7. 验证清单

| # | 检查 | 通过标准 |
|---|---|---|
| 1 | `ls /sys/class/backlight/` | `quard-display` |
| 2 | `cat .../brightness`；写 50 再读 | 100 → 50；screendump 变暗；写回 100 恢复 |
| 3 | `modetest -M quard-display -w <conn>:DPMS:3` | screendump 全黑；无 oops |
| 4 | `modetest -M quard-display -w <conn>:DPMS:0` | 画面恢复 |
| 5 | `modetest -M quard-display` | 2 个 plane（primary + overlay） |
| 6 | `modetest -M quard-display -a -s <conn>@<crtc>:1920x1080 -P <ovl>@<crtc>:640x480+100+100@AR24` | screendump 显示 overlay 区域 |
| 7 | overlay alpha（`-w <ovl>:alpha:32768` 或 `-P` 后属性） | 半透明可见底图 |
| 8 | `lsmod` / `dmesg` | 仅 `i2c_dev` 模块；无 out-of-tree taint |
| 9 | `i2cdetect -l`、`i2cdetect -y 0`、`cat /sys/bus/i2c/devices/0-0050/eeprom` | 与迁移前一致 |
| 10 | `dmesg \| grep -iE 'quard|drm|i2c'` | display/I2C adapter/EEPROM 均内置 probe 成功 |

## 8. 风险

1. `BACKLIGHT_CLASS_DEVICE=y` 后 `backlight.ko` 不再生成，overlay 残留必须删除。
2. overlay 每次 `gfx_update` 重混合，1080p 全屏 overlay 在 TCG 下变慢；验证用小区域。
3. `drm_plane_create_zpos_immutable_property` 要求所有 plane 都有 zpos。
4. 修改配置后外部模块（`quard_scratch`/`quard_gpio`）建议重编。
5. `drm_universal_plane_init` 需设 `.destroy = drm_plane_cleanup`，否则
   `drm_mode_config_cleanup` 调用空指针。
6. `modetest -w` 设 DPMS 时需 CRTC active（fbcon 已接管）；否则仅返回 0 无效果。
