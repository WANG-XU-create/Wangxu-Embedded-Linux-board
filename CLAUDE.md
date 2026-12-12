# Quard-Star 嵌入式 Linux 系统项目

基于 QEMU 8.0.0 riscv64 从零构建嵌入式 Linux 系统。当前已从复位向量跑到 BusyBox shell。

## 项目概览

- **目标**：从零构建 RISC-V 嵌入式 Linux，剖析上电到用户态的完整链路；用户重点是内核驱动开发。
- **仿真板**：Quard-Star（自定义 QEMU RISC-V 板卡）。
- **CPU**：sifive-u54（rv64imafdc），8 核；tdomain 占 CPU0，udomain 占 CPU1-7。
- **软件栈**：
  - BL1 lowlevelboot
  - OpenSBI 1.8.1（domain/PMP）
  - U-Boot 2022.07（boot.scr 自动启动）
  - Linux 6.6.164（7 CPU）
  - BusyBox 1.36.1（静态 initramfs，BusyBox init + inittab）
- **工作目录**：`/home/wang/Wangxu-Embedded-Linux-board`
- **工具链**：`/opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu-`

## 板卡硬件

| 外设 | 基地址 | 大小 | 说明 |
|------|--------|------|------|
| MROM (BL0) | `0x1000` | 60KB | 启动 ROM，reset vector @ 0x1004 |
| UART0 | `0x10000000` | 256B | NS16550A，PLIC IRQ 10，serial_hd(0) |
| UART1 | `0x10001000` | 256B | NS16550A，PLIC IRQ 11，归 tdomain |
| UART2 | `0x10002000` | 256B | NS16550A，PLIC IRQ 12，归 udomain |
| Scratch | `0x10003000` | 4KB | 自定义 MMIO；version/scratch；v2 使用 PLIC IRQ 13；v3 加定时器 + poll/ioctl |
| GPIO | `0x10005000` | 4KB | 自定义 GPIO 控制器；direction/output/input；32 lines；led0 接 pin0 |
| CLINT | `0x02000000` | 64KB | ACLINT：MSWI + MTIMER |
| PLIC | `0x0c000000` | 64MB | sifive,plic-1.0.0，64 source，7 priority，priority base 0x00 |
| PFlash | `0x20000000` | 32MB | CFI PFlash01，存放全部固件/内核/rootfs |
| DDR | `0x80000000` | 128MB | 系统内存 |

## 启动链路

```text
MROM reset (0x1004)
  → BL1 (pflash 0x0)
  → OpenSBI (pflash 0x1000)
      → tdomain CPU0: tmem 0x86000000, tdomain @ 0x86004000
      → udomain CPU1-7
  → U-Boot (pflash 0x100000)
      → boot.scr (pflash 0x1F00000)
      → cp.b + booti
  → Linux 6.6.164 @ 0x80200000
      → Linux DTB @ 0x83000000
      → virtio-blk /dev/vda（Buildroot ext4 持久 rootfs）
  → Buildroot init/getty → login
```

initramfs（pflash `0x1900000`）保留为回退启动方式，主启动路径已经改为 `/dev/vda` 上的 Buildroot rootfs。

## 存储与内存布局

### pflash（32MB @ 0x20000000）

| 偏移 | 内容 | 大小 |
|---|---|---|
| `0x000000` | BL1 | 4KB |
| `0x001000` | OpenSBI fw_jump.bin | 512KB |
| `0x081000` | 固件 DTB（cpu0 okay，给 tdomain/OpenSBI/U-Boot） | 16KB |
| `0x085000` | tdomain | 4KB |
| `0x086000` | Linux DTB（cpu0 disabled，uart1 disabled） | 16KB |
| `0x100000` | U-Boot | 2MB |
| `0x400000` | Linux Image | 21MB 预留 |
| `0x1900000` | initramfs | 6MB 预留 |
| `0x1F00000` | boot.scr | 64KB 预留 |
| `0x1F10000` | 空闲 | 约 0xF0000 |

### DRAM（128MB @ 0x80000000）

| 地址 | 内容 |
|---|---|
| `0x80000000` | OpenSBI 固件 |
| `0x80200000` | Linux Image（booti 最终位置，当前结束 `0x81578000`） |
| `0x82000000` | initramfs |
| `0x83000000` | Linux DTB |
| `0x84000000` | kernel 暂存地址 |
| `0x86000000` | tmem（tdomain，2MB，reserved-memory） |
| `0x86004000` | tdomain 代码（link/stack 在 tmem 内） |
| `0x87000000` | boot.scr 加载地址 |

## 关键设计决策

1. **resetvec = 0x1004**：与 sifive_e 一致；用 `lui t0, 0x20000` + `jr t0` 跳到 pflash。
2. **CPU 类型 sifive-u54**：OpenSBI 需要 `mscounteren` 等 CSR。
3. **CLINT 用 ACLINT API**：QEMU 8.0 中 `sifive_clint_create` 已移除。
4. **pflash 必须 32MB 整**：CFI 后端大小要与器件一致。
5. **双 DTB**：
   - 固件 DTB `output/opensbi/quard_star.dts`：cpu0 okay，供 OpenSBI/tdomain/U-Boot；
   - Linux DTB `output/opensbi/quard_star_linux.dts`：cpu0 disabled、UART1 disabled，供 Linux；
   - 两者分开放在 pflash `0x81000` 和 `0x86000`。
6. **tmem 在 0x86000000**：Linux Image 约 19.9MB，加载到 0x80200000 后结束于 0x81578000，与 tmem 不冲突；tdomain 链接/栈/BL1 拷贝地址同步迁移。
7. **U-Boot boot.scr 自动启动**：`CONFIG_BOOTCOMMAND` 只加载并 `source` boot.scr；具体地址/initrd 大小在 `output/lowlevelboot/boot.cmd`。
8. **PLIC priority base = 0x00**：与 Linux `sifive-plic` 驱动一致；用 0x04 会导致 Linux 写错优先级、UART IRQ 不触发。
9. **BusyBox init + inittab**：PID1 由 BusyBox init 承担，`askfirst` 启动 shell，解决控制终端/job control 问题；`/init -> sbin/init`。
10. **静态 BusyBox initramfs**：不依赖动态库；当前 cpio.gz 约 1.23MB。
11. **自定义 scratch MMIO**：`0x10003000`；v1 提供 version/scratch + sysfs；v2 已增加 PLIC IRQ 13 + 字符设备 `/dev/quard_scratch`，已验证。
12. **virtio-blk 持久 rootfs**：QEMU virtio-mmio 在 `0x10004000`，PLIC IRQ 14；Buildroot 生成的 ext4 `rootfs.ext4` 作为 QEMU hd0；boot.scr 使用 `root=/dev/vda rw` 且不再传 initrd；QEMU 写盘已验证持久化。
13. **BL1 冷启动 hart 控制**：BL1 在 hart0 跳 OpenSBI 前加延时，确保 OpenSBI 冷启动 hart 落在 udomain（CPU1-7）。否则 CPU0 可能抢到冷启动 hart，OpenSBI 只运行 tdomain，U-Boot 不会启动。
14. **scratch v3**：QEMUTimer 周期中断 + `poll`/`ioctl`；定时器周期/启停/计数寄存器；`/dev/quard_scratch`。
15. **GPIO/LED**：QEMU GPIO `0x10005000`（direction/output/input）；Linux 自定义 `gpio_chip` + `gpio-leds`；内核 `NEW_LEDS/LEDS_CLASS/LEDS_GPIO`；`led0` 接 pin0。

## 目录与关键文件

```text
Wangxu-Embedded-Linux-board/
├── qemu-8.0.0/hw/riscv/quard_star.c       # 板卡 + scratch 设备
├── output/opensbi/quard_star.dts           # 固件 DTB 源
├── output/opensbi/quard_star_linux.dts     # Linux DTB 源
├── output/lowlevelboot/startup.s           # BL1
├── output/lowlevelboot/boot.cmd / boot.scr # U-Boot 启动脚本
├── output/lowlevelboot/fw_uboot.bin        # 32MB pflash 镜像
├── output/trusted_domain/                  # tdomain
├── output/rootfs/                          # BusyBox rootfs
├── output/rootfs.cpio.gz                   # initramfs
├── u-boot-v2022.07/configs/quard-star_defconfig
├── linux/linux-6.6.164/                    # Linux
├── busybox-1.36.1/                         # BusyBox
├── drivers/quard_scratch/                  # scratch 外部模块
├── ROOTFS_UPDATE.md                        # rootfs/initramfs 更新固定流程
├── run.sh
└── build.sh                                # 含 rootfs 子命令；无参数时仍构建 fw.bin（旧流程）
```

## 构建命令

```bash
PROJECT=/home/wang/Wangxu-Embedded-Linux-board
CROSS=/opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu
```

### QEMU

```bash
cd $PROJECT/qemu-8.0.0/build
ninja -j$(nproc)
ninja install
```

### DTB

```bash
cd $PROJECT/output/lowlevelboot
dtc -I dts -O dtb ../opensbi/quard_star.dts -o quard_star.dtb
dtc -I dts -O dtb ../opensbi/quard_star_linux.dts -o quard_star_linux.dtb
```

### BL1 / tdomain

```bash
cd $PROJECT/output/lowlevelboot
${CROSS}-as -march=rv64imac_zicsr -mabi=lp64 startup.s -o startup.o
${CROSS}-ld -T boot.lds startup.o -o lowlevel_fw.elf
${CROSS}-objcopy -O binary lowlevel_fw.elf bl1.bin

cd $PROJECT/output/trusted_domain
${CROSS}-as -march=rv64imac_zicsr -mabi=lp64 startup.s -o startup.o
${CROSS}-ld -T link.lds startup.o -o trusted_domain.elf
${CROSS}-objcopy -O binary trusted_domain.elf trusted_domain.bin
```

### OpenSBI

```bash
cd $PROJECT/output/opensbi
make CROSS_COMPILE=${CROSS}- PLATFORM=generic \
     FW_JUMP=y FW_JUMP_ADDR=0x80200000 FW_JUMP_FDT_ADDR=0x81000000 \
     PLATFORM_RISCV_XLEN=64 -j$(nproc)
cp build/platform/generic/firmware/fw_jump.bin $PROJECT/output/lowlevelboot/opensbi.bin
```

### U-Boot

```bash
cd $PROJECT/u-boot-v2022.07
make quard-star_defconfig
make -j$(nproc)
```

`configs/quard-star_defconfig` 中包含：

```text
CONFIG_BOOTCOMMAND="cp.b 0x21F00000 0x87000000 0x10000; source 0x87000000"
```

### Linux

```bash
cd $PROJECT/linux/linux-6.6.164
make ARCH=riscv CROSS_COMPILE=${CROSS}- defconfig
make ARCH=riscv CROSS_COMPILE=${CROSS}- -j$(nproc) Image
```

### BusyBox / rootfs / 外部模块

- BusyBox：`busybox-1.36.1/`，保持 `CONFIG_STATIC=y`；
- rootfs 打包与 fw 更新：见 `ROOTFS_UPDATE.md`；
- scratch 模块：`cd drivers/quard_scratch && make`（Makefile 已固定 `ARCH := riscv`）。

### fw_uboot.bin 组装

以 32MB 零镜像为底，按 pflash 布局写入：

```bash
cd $PROJECT/output/lowlevelboot

# BL1 / OpenSBI / 固件 DTB / tdomain / Linux DTB
dd if=bl1_pad.bin          of=fw_uboot.bin conv=notrunc bs=1k seek=0
dd if=opensbi_pad.bin      of=fw_uboot.bin conv=notrunc bs=1k seek=4
dd if=dtb_pad.bin          of=fw_uboot.bin conv=notrunc bs=1k seek=516
dd if=td_pad.bin           of=fw_uboot.bin conv=notrunc bs=1k seek=532
dd if=linux_dtb_pad.bin    of=fw_uboot.bin conv=notrunc bs=1k seek=536

# U-Boot / Linux Image
dd if=$PROJECT/u-boot-v2022.07/u-boot.bin of=fw_uboot.bin conv=notrunc bs=1k seek=1024
dd if=image_pad.bin        of=fw_uboot.bin conv=notrunc bs=1k seek=4096

# initramfs / boot.scr：使用 ROOTFS_UPDATE.md 3.8 的固定流程
```

## 当前状态

- [x] QEMU 板卡 / UART×3 / CLINT / PLIC（priority 0x00）/ pflash
- [x] BL1 / OpenSBI 1.8.1 / tdomain（tmem 0x86000000）
- [x] U-Boot 2022.07 / boot.scr 自动启动
- [x] Linux 6.6.164 / 7 CPU / UART0+UART2 / PLIC
- [x] BusyBox 1.36.1 initramfs / BusyBox init + inittab / job control
- [x] scratch MMIO v1（0x10003000，version/scratch，sysfs）
- [x] scratch v2（PLIC IRQ 13 + 字符设备 /dev/quard_scratch）
- [x] Buildroot 2024.02 ext4 rootfs（virtio-blk /dev/vda，持久化验证通过）
- [x] scratch v3（QEMU 定时器 + poll/ioctl，/dev/quard_scratch）
- [x] GPIO/LED（QEMU GPIO 0x10005000 + gpio_chip + gpio-leds，led0）

## 内核 API 适配

外部内核模块按目标内核（Linux 6.6.164）的头文件编译，旧版教程的 API 不能直接照搬。

### class_create()

Linux 6.4 起去掉了 `struct module *owner` 参数：

| 内核版本 | 写法 |
|---|---|
| ≤ 6.3 / 旧教程 | `class_create(THIS_MODULE, "quard_scratch")` |
| 6.6 | `class_create("quard_scratch")` |

6.6 上用旧写法会编译失败：

```text
error: passing argument 1 of 'class_create' from incompatible pointer type
error: too many arguments to function 'class_create'
```

`file_operations.owner = THIS_MODULE` 仍然需要。遇到类似 API 差异，先查目标内核 `include/linux/` 里的函数原型。

## 约束与注意事项

- Linux Image 的 `image_size` 结束地址必须小于 `0x82000000`（initramfs），当前结束 `0x81578000`。
- initramfs 必须小于 6MB；boot.scr 固定在 pflash `0x1F00000`。
- 固件 DTB 保持 cpu0 okay；Linux DTB 保持 cpu0 disabled、UART1 disabled。
- 外部模块构建注意 shell 里可能导出 ARM 的 `ARCH`/`CROSS_COMPILE`；Makefile 用 `:=` 固定 RISC-V，或命令行显式传入。
- 外部模块 modpost 需要内核树的 `Module.symvers`；没有时先在内核树执行 `make modules`。
- PLIC priority base 必须保持 `0x00`；UART1 不在 udomain，Linux 不能访问。
- `riscv,isa` 目前走 deprecated fallback，功能正常；`#address-cells` 的 dtc warning 为提示性质。
- rootfs/initramfs 更新固定流程见 `ROOTFS_UPDATE.md`。
