# Quard-Star rootfs 更新流程

本文记录 Quard-Star 板卡的 rootfs 更新流程。当前主启动路径是 Buildroot ext4 持久 rootfs（virtio-blk `/dev/vda`）；BusyBox initramfs 保留为回退方式。驱动模块迭代固定流程见第 10 节。

适用环境：

| 组件 | 版本/位置 |
|---|---|
| QEMU | 8.0.0，`output/qemu/bin/qemu-system-riscv64` |
| U-Boot | 2022.07，`u-boot-v2022.07/` |
| Linux | 6.6.164，`linux/linux-6.6.164/` |
| BusyBox | 1.36.1，`busybox-1.36.1/` |
| 交叉工具链 | `/opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu-` |
| 固件镜像 | `output/lowlevelboot/fw_uboot.bin`（32MB pflash） |
| 启动脚本 | `output/lowlevelboot/boot.cmd` / `boot.scr` |

---

## 1. 当前启动架构

U-Boot 不再手工输入任何命令，`bootcmd` 只做两件事：

```text
从 pflash 0x1F00000 拷贝 boot.scr 到 DRAM 0x87000000
source 0x87000000
```

`boot.scr` 内部完成：

```text
设置 bootargs
拷贝 Linux DTB 到 0x83000000
拷贝 initramfs 到 0x82000000
拷贝 kernel Image 到 0x84000000
booti <kernel> <initrd>:<size> <dtb>
```

### pflash 布局（32MB）

| pflash 偏移 | 内容 | 大小 |
|---|---|---|
| `0x000000` | BL1 | 4KB |
| `0x001000` | OpenSBI | 512KB |
| `0x081000` | 固件 DTB（cpu0 okay，给 tdomain/OpenSBI） | 16KB |
| `0x085000` | tdomain | 4KB |
| `0x086000` | Linux DTB（cpu0 disabled） | 16KB |
| `0x100000` | U-Boot | 2MB |
| `0x400000` | Linux Image | 21MB 预留 |
| `0x1900000` | initramfs | 6MB 预留 |
| `0x1F00000` | boot.scr | 64KB 预留 |
| `0x1F10000` | 空闲 | 约 0xF0000 |

### DRAM 关键地址

| 地址 | 内容 |
|---|---|
| `0x80000000` | OpenSBI 固件 |
| `0x80200000` | Linux Image（由 booti 搬入） |
| `0x82000000` | initramfs |
| `0x83000000` | Linux DTB |
| `0x84000000` | kernel 暂存地址（booti 从中搬到 0x80200000） |
| `0x86000000` | tmem（tdomain，2MB，reserved-memory） |
| `0x87000000` | boot.scr 加载地址 |

当前内核结束地址为 `0x81578000`，initramfs 在 `0x82000000`，二者不重叠。

---

## 2. 首次配置（如果 boot.scr 自动启动尚未启用）

### 2.1 创建 boot.cmd

```bash
PROJECT=/home/wang/Wangxu-Embedded-Linux-board
cd $PROJECT/output/lowlevelboot

cat > boot.cmd <<'EOF'
setenv bootargs 'console=ttyS0 earlycon=uart8250,mmio,0x10000000'

setenv kernel_pflash 0x20400000
setenv kernel_addr   0x84000000
setenv kernel_size   0x1500000

setenv dtb_pflash    0x20086000
setenv dtb_addr      0x83000000

setenv initrd_pflash 0x21900000
setenv initrd_addr   0x82000000
setenv initrd_size   0x13b613

cp.b ${dtb_pflash} ${dtb_addr} 0x4000
cp.b ${initrd_pflash} ${initrd_addr} ${initrd_size}
cp.b ${kernel_pflash} ${kernel_addr} ${kernel_size}
booti ${kernel_addr} ${initrd_addr}:${initrd_size} ${dtb_addr}
EOF
```

这里的 `initrd_size` 是当前 BusyBox initramfs 的大小，日常更新时会被自动改写。

### 2.2 生成 boot.scr 并写入 pflash

```bash
cd $PROJECT/output/lowlevelboot

$PROJECT/u-boot-v2022.07/tools/mkimage \
  -A riscv -O linux -T script -C none \
  -n "Quard-Star boot" \
  -d boot.cmd boot.scr

dd if=boot.scr of=fw_uboot.bin \
   conv=notrunc bs=1k seek=$((0x1F00000/1024)) status=none
```

`0x1F00000 / 1024 = 31744`。

### 2.3 修改 U-Boot bootcmd

在 `u-boot-v2022.07/configs/quard-star_defconfig` 末尾加入：

```text
CONFIG_BOOTCOMMAND="cp.b 0x21F00000 0x87000000 0x10000; source 0x87000000"
```

重新生成配置并编译 U-Boot：

```bash
cd $PROJECT/u-boot-v2022.07

export CROSS_COMPILE=/opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu-
export ARCH=riscv

make quard-star_defconfig
grep CONFIG_BOOTCOMMAND .config
make -j$(nproc)
```

预期 `.config`：

```text
CONFIG_BOOTCOMMAND="cp.b 0x21F00000 0x87000000 0x10000; source 0x87000000"
CONFIG_CMD_SOURCE=y
```

把新的 `u-boot.bin` 写回 pflash：

```bash
dd if=$PROJECT/u-boot-v2022.07/u-boot.bin \
   of=$PROJECT/output/lowlevelboot/fw_uboot.bin \
   conv=notrunc bs=1k seek=1024 status=none
```

---

## 3. 日常更新 rootfs（initramfs 回退方式）

以下步骤只在 initramfs 内容变化时执行，**不需要重新编译 U-Boot**。Buildroot 持久 rootfs 和驱动迭代见第 10 节。

### 3.1 如果 BusyBox 配置/applet 有变化

```bash
PROJECT=/home/wang/Wangxu-Embedded-Linux-board
ROOTFS=$PROJECT/output/rootfs
BUSYBOX=$PROJECT/busybox-1.36.1

cd $BUSYBOX
make -j$(nproc)
make CONFIG_PREFIX=$ROOTFS install
```

注意保持 `CONFIG_STATIC=y`，否则 initramfs 里还需要额外放 glibc 动态库。

### 3.2 rootfs 的 /init、inittab 和 rcS

直接修改 `$ROOTFS` 下的文件即可。当前 `/init` 是 BusyBox init 的符号链接：

```text
/init -> sbin/init
```

`/etc/inittab`：

```text
::sysinit:/etc/init.d/rcS
::askfirst:-/bin/sh
::ctrlaltdel:/sbin/reboot
::shutdown:/bin/umount -a -r
```

`/etc/init.d/rcS`：

```sh
#!/bin/sh
mount -t proc none /proc
mount -t sysfs none /sys
mount -t devtmpfs none /dev
```

PID1 是 BusyBox init，`askfirst` 启动的 shell 会获得控制终端，job control 正常。启动时会提示 `Please press Enter to activate this console.`，按回车后进入 `/ #`。

### 3.3 重新生成 initramfs

```bash
cd $ROOTFS
find . | cpio -o -H newc | gzip -9 > $PROJECT/output/rootfs.cpio.gz
```

### 3.4 计算新大小并改写 boot.cmd

```bash
SIZE=$(stat -c %s $PROJECT/output/rootfs.cpio.gz)
SIZE_HEX=$(printf '0x%x' "$SIZE")
echo "initrd size: $SIZE bytes ($SIZE_HEX)"

cd $PROJECT/output/lowlevelboot
sed -i "s/^setenv initrd_size .*/setenv initrd_size $SIZE_HEX/" boot.cmd
grep '^setenv initrd_size' boot.cmd
```

### 3.5 重新生成 boot.scr

```bash
cd $PROJECT/output/lowlevelboot

$PROJECT/u-boot-v2022.07/tools/mkimage \
  -A riscv -O linux -T script -C none \
  -n "Quard-Star boot" \
  -d boot.cmd boot.scr
```

### 3.6 写回 fw_uboot.bin

```bash
cd $PROJECT/output/lowlevelboot

# 新的 boot.scr
dd if=boot.scr of=fw_uboot.bin \
   conv=notrunc bs=1k seek=$((0x1F00000/1024)) status=none

# 新的 initramfs
dd if=$PROJECT/output/rootfs.cpio.gz of=fw_uboot.bin \
   conv=notrunc bs=1M seek=25 status=none
```

`seek=25` 对应 pflash 偏移 `0x1900000`。

### 3.7 启动

```bash
cd $PROJECT
./run.sh
```

U-Boot 5 秒倒计时后自动执行 bootcmd，进入 BusyBox shell。

### 3.8 固定更新流程（汇总，直接复制执行）

日常更新 rootfs/initramfs，包括新增文件或内核模块，固定按下面这一块执行。
详细说明见 3.1~3.7，本节是可复制的一键版本。

```bash
PROJECT=/home/wang/Wangxu-Embedded-Linux-board
ROOTFS=$PROJECT/output/rootfs

# ① 需要时把新文件/模块放进 rootfs
#    示例：新的驱动模块
# PROJECT=/home/wang/Wangxu-Embedded-Linux-board
# cp $PROJECT/drivers/quard_scratch/quard_scratch.ko $PROJECT/output/rootfs/root/
#    其他文件按目标路径放到 $ROOTFS 对应目录

# ② 重新生成 initramfs
cd $ROOTFS
find . | cpio -o -H newc | gzip -9 > $PROJECT/output/rootfs.cpio.gz

# ③ 计算新大小并更新 boot.cmd
SIZE=$(stat -c %s $PROJECT/output/rootfs.cpio.gz)
SIZE_HEX=$(printf '0x%x' "$SIZE")
echo "initrd size: $SIZE ($SIZE_HEX)"

cd $PROJECT/output/lowlevelboot
sed -i "s/^setenv initrd_size .*/setenv initrd_size $SIZE_HEX/" boot.cmd
grep '^setenv initrd_size' boot.cmd

# ④ 重新生成 boot.scr
$PROJECT/u-boot-v2022.07/tools/mkimage \
  -A riscv -O linux -T script -C none \
  -n "Quard-Star boot" \
  -d boot.cmd boot.scr

# ⑤ 写回 fw_uboot.bin
dd if=boot.scr of=fw_uboot.bin \
   conv=notrunc bs=1k seek=$((0x1F00000/1024)) status=none
dd if=$PROJECT/output/rootfs.cpio.gz of=fw_uboot.bin \
   conv=notrunc bs=1M seek=25 status=none

# ⑥ 启动
cd $PROJECT
./run.sh
```
# 也可以直接运行/home/wang/Wangxu-Embedded-Linux-board 下的build.sh
# 运行前需要把新文件/模块拷进 output/rootfs，需要先手动放入，再执行 ./build.sh rootfs
执行后的检查点：

1. `SIZE` 必须小于 6MB（initramfs pflash 槽上限）；
2. initramfs 必须写到 pflash `0x1900000`（`seek=25`）；
3. boot.scr 必须写到 `0x1F00000`；
4. 启动后如果看不到变化，先确认 `fw_uboot.bin` 的修改时间，再确认 U-Boot 是否加载了新的 boot.scr；
5. 新增模块时，启动后先 `insmod /root/xxx.ko` 再验证 sysfs/设备节点。

---

## 4. 验证

进入 shell 后：

```sh
cat /proc/cpuinfo
cat /proc/interrupts
mount
dmesg | grep -i initramfs
```

预期：

- 7 个 CPU；
- `riscv-timer`、`ttyS0` 中断正常；
- `/proc`、`/sys`、`/dev` 已挂载；
- 能看到 initramfs 解包和 `Run /init as init process`；
- 使用 BusyBox init 时会看到 `Please press Enter to activate this console.`，按回车进入 `/ #`。

job control 验证：

```sh
tty
sleep 100 &
jobs
```

---

## 5. 更新内核或 DTB 时的额外步骤

### 5.1 更新 Linux Image

1. 重新编译 `linux/linux-6.6.164` 的 `Image`；
2. 确认 `image_size`，用 `od` 看 Image 头：

   ```bash
   od -An -tx8 -j 8 -N 16 arch/riscv/boot/Image
   ```

   第二个值是 `image_size`，必须满足：

   ```text
   0x80200000 + image_size < 0x82000000   （不能压到 initramfs）
   ```

   当前 Image 的 `image_size` 为 `0x1378000`，结束于 `0x81578000`，安全；
3. 写入 pflash `0x400000`，并更新 `boot.cmd` 里的 `kernel_size`（当前 `0x1500000`）：

   ```bash
   dd if=<kernel>/arch/riscv/boot/Image of=fw_uboot.bin \
      conv=notrunc bs=1k seek=4096 status=none
   ```

### 5.2 更新 Linux DTB

```bash
dtc -I dts -O dtb quard_star_linux.dts -o quard_star_linux.dtb
dd if=quard_star_linux.dtb of=fw_uboot.bin \
   conv=notrunc bs=1k seek=536 status=none
```

`0x86000 / 1024 = 536`。`boot.cmd` 里的 `dtb_pflash` 保持不变。

### 5.3 更新固件 DTB/tdomain

固件 DTB 在 `0x81000`，tdomain 在 `0x85000`，与 Linux DTB 是分开的。修改它们时注意同时更新 BL1/tdomain 相关地址，并保持固件 DTB 中 `cpu0 status = "okay"`，否则 tdomain 不会被 OpenSBI 分配 CPU0。

---

## 6. 空间与地址约束

| 区域 | 范围 | 大小 | 当前使用 |
|---|---|---|---|
| kernel pflash 槽 | `0x400000 ~ 0x1900000` | 21MB | Image 19.9MB |
| initramfs pflash 槽 | `0x1900000 ~ 0x1F00000` | 6MB | 当前约 1.23MB |
| boot.scr 槽 | `0x1F00000 ~ 0x1F10000` | 64KB | 几百字节 |
| DRAM kernel | `0x80200000` 起 | — | 结束 `0x81578000` |
| DRAM initrd | `0x82000000 ~ 0x83000000` | 16MB 可用 | 与 DTB 之间 |
| DRAM Linux DTB | `0x83000000` | 16KB | — |
| DRAM tmem | `0x86000000 ~ 0x86200000` | 2MB | tdomain 保留 |

关键限制：

1. **initramfs 必须小于 6MB**，否则会覆盖 boot.scr；
2. **Image 结束地址必须小于 0x82000000**，否则会覆盖 initramfs；
3. **Image 大小不能超过 21MB**，否则会覆盖 initramfs pflash 槽；
4. initramfs 大小必须小于 16MB（`0x82000000 ~ 0x83000000`），实际受 6MB pflash 槽限制。

如果 initramfs 要超过 6MB，有两个方向：

- 把 boot.scr 移到 `0x1FF0000`（32MB 顶部 64KB），initramfs 槽扩展到约 6.9MB，同时修改 U-Boot `CONFIG_BOOTCOMMAND` 里的源地址为 `0x21FF0000` 并重编 U-Boot；
- 或者给板卡增加块设备（virtio-blk/MMC），改用持久化根文件系统，不再把大 rootfs 放进 pflash。

### 6.1 512MB 内存（2026-12-19 起）

| 位置 | 值 |
|---|---|
| QEMU `mc->default_ram_size`（`quard_star.c`） | `512 * MiB` |
| `run.sh` `-m` | `512M` |
| 两份 DTB `memory@80000000` reg | `<0x0 0x80000000 0x0 0x20000000>` |
| 两份 DTB `umem` order | `<29>`（2^29 = 512MB） |
| 内核 CMA | `CONFIG_CMA=y`、`CONFIG_DMA_CMA=y`、`CONFIG_CMA_SIZE_MBYTES=64` |

Display 驱动相关（2026-12-20 起）：`quard_display` 已移入内核树 `linux/linux-6.6.164/drivers/gpu/drm/quard/`，`CONFIG_DRM=y`、`CONFIG_I2C=y`（`DRM` 的 `select I2C` 连带）、`CONFIG_DRM_QUARD=y`，全部内置进 Image；DT 提供 5 档 `display-timings`（1920×1080/1280×720/1024×768/800×600/640×480）。

Display 深入（2026-12-20 第三轮起）：`quard_i2c`/`quard_eeprom` 也已迁入内核树（`drivers/i2c/busses/i2c-quard.c` + `CONFIG_I2C_QUARD=y`，`drivers/misc/eeprom/quard_eeprom.c` + `CONFIG_EEPROM_QUARD=y`），`CONFIG_BACKLIGHT_CLASS_DEVICE=y`（被 `DRM_QUARD` select）。overlay 的 `/lib/modules/6.6.164/` 只剩 `i2c-dev.ko`（`kernel/drivers/i2c/`），另有 `/root/quard_gpio.ko`、`/root/quard_scratch.ko`；`/etc/init.d/S99quard-modules` 开机执行 `depmod` 后只 `modprobe i2c_dev`。`lsmod` 仅 `i2c_dev`，`/proc/sys/kernel/tainted` 为 0。

> 注意：改了影响结构体布局的内核配置（例如 `CONFIG_CMA` 给 `struct device` 加 `cma_area`）后，必须用 `make clean && make` 重新编译所有外部模块，否则旧 `.ko` 运行时字段偏移错位会 oops。Buildroot 的 `output/target` 是累积目录，从 overlay 删除模块后需先 `rm -rf output/target/lib/modules` 再 `make`。

---

## 7. 常见问题

| 现象 | 原因 | 处理 |
|---|---|---|
| `Zero length ???` | `cp.b` 长度是 0，`initrd_size` 没更新或被写成占位符 | 检查 `boot.cmd` 里的 `initrd_size`，重新生成 boot.scr |
| `VFS: Unable to mount root fs` | initramfs 没有加载，或 `booti` 第二个参数缺失 | 检查 initrd pflash 地址、大小、`booti` 参数 |
| `Unpacking initramfs...` 后失败 | cpio.gz 损坏或大小不对 | `gzip -t`，重新生成 cpio.gz，更新 `initrd_size` |
| boot.scr 没有执行 | U-Boot bootcmd 未生效，或 `source` 失败 | `grep CONFIG_BOOTCOMMAND .config`，确认 boot.scr 写入了 `0x1F00000` |
| 启动后进入旧 rootfs | initramfs 没有重新写入 `0x1900000` | 重新执行 3.6 的 `dd` |
| 内核启动后 tdomain 消失 | 固件 DTB 的 `cpu0` 被禁用 | 固件 DTB 保持 `status = "okay"`，Linux 用单独 DTB |
| PLIC 提示 `Invalid cpuid for context 1` | Linux DTB 中 cpu0 disabled，PLIC 跳过 CPU0 context | 预期现象，不影响 CPU1-7 |
| UART1 访问异常 | Linux DTB 中 UART1 未禁用 | Linux DTB 的 `serial@10001000` 保持 `status = "disabled"` |
| `can't access tty; job control turned off` | `/init` 直接 exec shell，没有控制终端 | 使用 BusyBox init + inittab（见 3.2），或 `/init` 使用 `cttyhack` |

---

## 8. 相关文件

| 文件 | 作用 |
|---|---|
| `output/lowlevelboot/boot.cmd` | 可读的启动脚本源文件 |
| `output/lowlevelboot/boot.scr` | mkimage 打包后的 U-Boot 脚本 |
| `output/lowlevelboot/fw_uboot.bin` | 32MB pflash 完整镜像 |
| `output/rootfs/` | BusyBox rootfs 目录 |
| `output/rootfs/init` | 指向 `sbin/init` 的符号链接 |
| `output/rootfs/etc/inittab` | BusyBox init 配置 |
| `output/rootfs/etc/init.d/rcS` | 挂载 proc/sys/dev 的启动脚本 |
| `output/rootfs.cpio.gz` | 打包后的 initramfs |
| `output/lowlevelboot/fw.bin` | 不带 U-Boot 的旧构建产物，当前启动不使用 |
| `u-boot-v2022.07/configs/quard-star_defconfig` | U-Boot 配置，含 `CONFIG_BOOTCOMMAND` |
| `u-boot-v2022.07/tools/mkimage` | 生成 boot.scr 的主机工具 |
| `run.sh` | 启动 QEMU |

---

## 9. 变更记录

| 日期 | 说明 |
|---|---|
| 2026-12-06 | 初始版本：记录 boot.scr 自动启动方案和 BusyBox initramfs 更新流程 |
| 2026-12-06 | rootfs init 改为 BusyBox init + inittab，修复 tty/job control |
| 2026-12-12 | 新增第 10 节：Buildroot 持久 rootfs 驱动迭代固定流程 |
| 2026-12-19 | 512MB 内存、display 子系统（quard-display + DRM）、CMA 配置 |
| 2026-12-20 | 多 timing（DT 5 档）、显示驱动移入内核树 `drivers/gpu/drm/quard/`（DRM=y / DRM_QUARD=y / I2C=y 内置）；外部模块需重编 |
| 2026-12-20 | display 深入：QEMU POWER + overlay 寄存器；Linux backlight 设备 + 标准 DPMS + overlay plane；`quard_i2c`/`quard_eeprom` 迁入内核树（I2C_QUARD=y / EEPROM_QUARD=y / BACKLIGHT_CLASS_DEVICE=y）；overlay 仅剩 `i2c-dev.ko`，S99 只加载 `i2c_dev`，`tainted=0` |

---

## 10. Buildroot 持久 rootfs 驱动迭代固定流程

当前主启动路径是 Buildroot ext4 rootfs（virtio-blk `/dev/vda`），initramfs 只是回退。驱动模块迭代按下面固定流程执行，不需要改 boot.scr 或 pflash。

### 10.1 前提

- Buildroot 位于 `buildroot-2024.02/`；
- overlay 目录为 `buildroot-2024.02/board/quard-star/rootfs-overlay/`；
- Buildroot 已配置 `BR2_ROOTFS_OVERLAY` 指向该 overlay；
- 驱动模块在 `drivers/quard_scratch/`，已用内核 6.6.164 的 `Module.symvers` 编译。

### 10.2 固定步骤

```bash
PROJECT=/home/wang/Wangxu-Embedded-Linux-board
BR=$PROJECT/buildroot-2024.02
OVERLAY=$BR/board/quard-star/rootfs-overlay

# ① 编译驱动模块
cd $PROJECT/drivers/quard_scratch
make
file quard_scratch.ko

# ② 更新 overlay
mkdir -p $OVERLAY/root
cp quard_scratch.ko $OVERLAY/root/

# ③ 重建 Buildroot rootfs
cd $BR
make -j$(nproc)
ls -l output/images/rootfs.ext4

# ④ 替换 QEMU 使用的 rootfs
cp output/images/rootfs.ext4 $PROJECT/output/rootfs.ext4

# ⑤ 启动
cd $PROJECT
./run.sh
```

登录 Buildroot 后验证：

```sh
ls -l /root/quard_scratch.ko
insmod /root/quard_scratch.ko
dmesg | tail
ls -l /dev/quard_scratch
cat /sys/bus/platform/devices/10003000.scratch/version
```

### 10.3 检查点

1. `quard_scratch.ko` 必须是 RISC-V relocatable，vermagic 与内核 6.6.164 一致；
2. overlay 目录必须与 Buildroot 的 `BR2_ROOTFS_OVERLAY` 完全一致；
3. `make` 后 `output/images/rootfs.ext4` 的修改时间必须更新；
4. `output/rootfs.ext4` 必须被替换，否则 QEMU 仍然使用旧 rootfs；
5. 启动后 `insmod` 成功，`/dev/quard_scratch` 出现，version 正确。

### 10.4 注意

- 直接覆盖 `output/rootfs.ext4` 会丢失 QEMU 里对旧 rootfs 的修改；需要保留时先 `mount -o loop` 备份；
- 模块最终可以放到 `/lib/modules/6.6.164/extra/` 并在 Buildroot 里执行 `depmod`，用 `modprobe` 加载；当前放 `/root` 只是为了测试方便；
- 如果 `insmod` 报 `invalid module format`，先检查内核和模块是否使用同一套 `Module.symvers`/工具链；
- 如果 Buildroot `make` 后 overlay 没有生效，检查 `BR2_ROOTFS_OVERLAY` 是否为绝对路径。

### 10.5 变体：模块放 `/lib/modules`（标准布局）

需要 `depmod`/`modprobe` 时按下面做：

1. Buildroot 的 BusyBox 打开 `CONFIG_DEPMOD`：

   ```sh
   sed -i 's/^# CONFIG_DEPMOD is not set/CONFIG_DEPMOD=y/' \
       $BR/package/busybox/busybox.config
   cd $BR && make busybox-reconfigure && make -j$(nproc)
   ```

2. 模块放 overlay：

   - 内核模块：`lib/modules/6.6.164/kernel/drivers/i2c/`（如 `i2c-dev.ko`）；
   - 外部模块：`lib/modules/6.6.164/extra/`（如 `quard_scratch.ko`、`quard_gpio.ko`）。
   - 说明（2026-12-20 第三轮后）：`CONFIG_DRM=y` 连带 `CONFIG_I2C=y`，`i2c-core` 已内置；`quard_display`/`quard_i2c`/`quard_eeprom`/`backlight` 也全部内置，不再生成对应 `.ko`；仅 `i2c-dev.ko` 仍为模块。

3. 机内加载：

   ```sh
   depmod          # BusyBox depmod 不支持 -a
   modprobe i2c_dev
   ```

   模块名用下划线形式；`depmod` 之后才会生成 `modules.dep`。`quard_display`/`drm`/`quard_i2c`/`quard_eeprom`/`backlight` 已内置，无需 `modprobe`。

