# Quard-Star 嵌入式 Linux 系统项目

基于 QEMU 8.0.0 riscv64 从零构建嵌入式 Linux 系统。

## 项目概览

- **目标**: 构建完整的 RISC-V 嵌入式 Linux 系统
- **仿真板**: Quard-Star（自定义 QEMU RISC-V 板卡）
- **CPU**: sifive-u54 (rv64imafdc)，8核 SMP
- **工作目录**: `/home/wang/qemu-8.0.0`

## Quard-Star 板卡硬件规格

| 外设 | 基地址 | 大小 | 说明 |
|------|--------|------|------|
| MROM (BL0) | `0x1000` | 60KB | 启动 ROM，reset vector @ 0x1004 |
| UART0 | `0x10000000` | 256B | NS16550A, IRQ=10, serial_hd(0) |
| UART1 | `0x10001000` | 256B | NS16550A, IRQ=11, serial_hd(1) |
| UART2 | `0x10002000` | 256B | NS16550A, IRQ=12, serial_hd(2) |
| CLINT | `0x2000000` | 64KB | riscv,clint0 (per-hart SWI + MTIMER) |
| PLIC | `0xc000000` | 64MB | sifive,plic-1.0.0 (64源, 7优先级) |
| Flash | `0x20000000` | 32MB | CFI PFlash01, 存放 BL1+OpenSBI+DTB |
| DDR | `0x80000000` | 128MB | 系统内存 |

## 启动流程

```
BL0 (MROM @ 0x1004)
  → lui t0, 0x20000 → 跳转 0x20000000
    → BL1 (lowlevelboot @ pflash 0x20000000, 4KB)
      → 打印 "BL1: jump OpenSBI"
      → memcpy OpenSBI       → DDR 0x80000000 (512KB)
      → memcpy DTB           → DDR 0x81000000 (16KB)
      → memcpy trusted_domain → DDR 0x81004000 (4KB)
      → jr OpenSBI (a0=hartid, a1=DTB addr)
        → OpenSBI v1.8.1
          → 初始化 Domain, PMP, S-mode
          → CPU0 → tdomain → 跳转 0x81004000 → trusted_domain (串口打印 + idle)
          → CPU1~7 → udomain → 等待 next stage @ 0x80200000 (U-Boot)
```

## pflash 布局 (32MB @ 0x20000000)

| 偏移 | 组件 | 大小 |
|------|------|------|
| 0x00000 | BL1 (lowlevelboot) | 4KB padded |
| 0x01000 | OpenSBI fw_jump.bin | 512KB padded |
| 0x81000 | DTB | 16KB padded |
| 0x85000 | trusted_domain.bin | 4KB padded |

## 关键文件

```
/home/wang/
├── qemu-8.0.0/
│   ├── hw/riscv/quard_star.c          # QEMU 板卡注册代码
│   ├── include/hw/riscv/quard_star.h  # 板卡头文件
│   ├── hw/riscv/Kconfig               # QUARD_STAR config entry
│   ├── hw/riscv/meson.build           # 编译 quard_star.c
│   └── configs/devices/riscv64-softmmu/default.mak  # CONFIG_QUARD_STAR=y
├── build.sh                           # 全项目构建脚本
├── run.sh                             # QEMU 启动脚本
└── output/
    ├── qemu/bin/qemu-system-riscv64   # 编译产物
    ├── opensbi/
    │   ├── quard_star.dts             # 设备树源文件 (含 Domain 配置)
    │   ├── quard_star.dtb             # 编译后设备树
    │   └── ...                        # OpenSBI 源码 (platform: generic)
    ├── lowlevelboot/
    │   ├── startup.s                  # BL1 汇编源码
    │   ├── boot.lds                   # BL1 链接脚本 (ORIGIN=0x20000000)
    │   ├── fw.bin                     # 最终 32MB pflash 镜像
    │   └── opensbi_pad.bin            # OpenSBI 填充后 (512KB, 构建中间产物)
    └── trusted_domain/
        ├── startup.s                  # tdomain 测试程序 (UART 打印 + idle)
        └── link.lds                   # 链接脚本 (ORIGIN=0x81004000)
```

## 编译命令

```bash
# 交叉编译器 (Buildroot toolchain)
CROSS_PREFIX=/opt/riscv64-lp64d--glibc--bleeding-edge-2025.08-1/bin/riscv64-buildroot-linux-gnu

# BL1 编译
${CROSS_PREFIX}-as -march=rv64imac_zicsr -mabi=lp64 startup.s -o startup.o
${CROSS_PREFIX}-ld -T boot.lds startup.o -o lowlevel_fw.elf
${CROSS_PREFIX}-objcopy -O binary lowlevel_fw.elf bl1.bin

# DTB 编译
dtc -I dts -O dtb quard_star.dts -o quard_star.dtb

# OpenSBI 编译 (使用 generic 平台)
make CROSS_COMPILE=${CROSS_PREFIX}- PLATFORM=generic \
     FW_JUMP=y FW_JUMP_ADDR=0x80200000 FW_JUMP_FDT_ADDR=0x81000000 \
     PLATFORM_RISCV_XLEN=64 -j$(nproc)

# QEMU 编译
cd qemu-8.0.0/build && ninja -j$(nproc)
# 或: ../configure ... && make -j16 && make install

# 完整构建: bash build.sh
# 启动测试: bash run.sh
```

## 已实现的关键设计决策

1. **resetvec = 0x1004**（不是 0x1000），与 sifive_e 一致
2. **lui 而非 auipc** 用于 reset vector 跳转（绝对地址 0x20000000）
3. **CPU 类型**: `TYPE_RISCV_CPU_SIFIVE_U54` (即 `"sifive-u54-riscv-cpu"`)，因为 `rv64` 缺少 OpenSBI 需要的 mscounteren CSR
4. **CLINT 使用 ACLINT API**: QEMU 8.0 中 `sifive_clint_create` 已移除，用 `riscv_aclint_swi_create` + `riscv_aclint_mtimer_create` 替代
5. **pflash 需 32MB 整**: 固件必须填充到完整 32MB
6. **Domain 配置通过 DTB**: tdomain (安全域, CPU0, tmem enforce) + udomain (Linux域, CPU1-7)

## trusted_domain (tdomain 测试程序)

链接地址 `0x81004000`，运行在 tmem 内，S-mode。通过轮询 UART0 打印信息后进入 idle。

```bash
# 编译
${CROSS_PREFIX}-as -march=rv64imac_zicsr -mabi=lp64 startup.s -o startup.o
${CROSS_PREFIX}-ld -T link.lds startup.o -o trusted_domain.elf
${CROSS_PREFIX}-objcopy -O binary trusted_domain.elf trusted_domain.bin
```

DRAM 内存布局 (OpenSBI + tmem):
| 地址 | 内容 | 大小 |
|------|------|------|
| 0x80000000 | OpenSBI firmware | 407KB |
| 0x81000000 | DTB (传递给 OpenSBI) | ~5KB |
| 0x81004000 | trusted_domain.bin | ~310B |

## OpenSBI Domain 配置

| Domain | HARTs | 内存区域 | 特征 |
|--------|-------|---------|------|
| tdomain | CPU0 | tmem (2MB @ 0x81000000, enforce 0x7f), UART, CLINT, PLIC | 安全域，系统复位/挂起 |
| udomain | CPU1-7 | DDR (128MB @ 0x80000000, 0x3f), UART, CLINT, PLIC | Linux 域，不可系统复位 |

## 当前状态

- [x] QEMU 板卡注册 (quard-star)
- [x] MROM reset vector
- [x] NS16550A UART×3 + CLINT + PLIC
- [x] pflash CFI 支持
- [x] BL1 启动加载器 (lowlevelboot)
- [x] OpenSBI v1.8.1 移植启动
- [x] Domain 安全域配置 (tdomain + udomain)
- [x] trusted_domain 测试程序 (验证 tdomain 启动 + UART)
- [ ] U-Boot 移植
- [ ] Linux Kernel 移植
- [ ] Buildroot 根文件系统
