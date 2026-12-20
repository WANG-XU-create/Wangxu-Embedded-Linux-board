# Quard-Star I2C 子系统设计（QEMU 控制器 + Linux adapter/client）

日期：2026-12-12
状态：待评审
范围：在 Quard-Star 板上新增 I2C 控制器与 24C02 EEPROM，打通 Linux I2C 子系统
（`i2c_adapter` → `i2c-core` → `i2c_client` → sysfs/i2c-tools）。

## 1. 目标

1. QEMU 侧新增 `quard-i2c` 控制器（SysBusDevice），复用 QEMU 原生 I2C 总线与
   `at24c-eeprom` 从机模型（0x50，256 字节）。
2. Linux 侧新增 adapter 驱动，实现 `master_xfer` 与 `smbus_xfer` 两条路径。
3. Linux 侧新增 client 驱动，匹配 DT 中的 EEPROM 子节点，通过 sysfs 读写 256 字节。
4. 用 `i2c-tools`（`i2cdetect`/`i2cget`/`i2cset`）和 sysfs 属性做端到端验证。

## 2. 非目标

- 不实现 I2C 中断（控制器为纯轮询），不占用 PLIC 中断源。
- 不实现 SMBus BLOCK_DATA、PROCESS_CALL、I2C_SLAVE 等模式。
- 不实现 EEPROM 写周期延时与页写边界（QEMU 模型无此约束；代码中留注释）。
- 不做 EEPROM 掉电持久化（QEMU at24c 模型默认是纯内存）。
- 不启用内核 at24 驱动（client 层自己写，学习目的）。

## 3. 总体架构

```text
用户态                    内核                         QEMU
i2cdetect/i2cget  ──►  /dev/i2c-0 (i2c-dev)
                              │
quard_eeprom (client) ──► i2c-core ──► quard_i2c (adapter)
   sysfs eeprom                 │            │ MMIO 0x10006000
                                │            ▼
                                │        quard-i2c 控制器
                                │            │ i2c-bus "i2c"
                                │            ▼
                                │        at24c-eeprom @0x50 (256B)
```

数据流：client 或 i2c-dev 发出 SMBus/`i2c_msg` 请求 → `i2c-core` 路由到
adapter 的 `smbus_xfer`/`master_xfer` → 驱动逐字节操作 CTRL/STATUS/ADDR/DATA →
QEMU 控制器调用 `i2c_start_transfer`/`i2c_send`/`i2c_recv`/`i2c_end_transfer` →
at24c 模型完成 ACK/NAK 与地址指针语义。

## 4. 控制器寄存器（MMIO，4KB @ 0x10006000）

32 位访问，4 字节对齐。

| 偏移 | 名称 | 读写 | 语义 |
|---|---|---|---|
| 0x00 | CTRL | W | bit0 START：用 ADDR 发起（或重复发起）传输；bit1 STOP：结束传输；bit2 READ：本次 START 的方向（1=读） |
| 0x04 | STATUS | R | bit0 BUSY（START 成功到 STOP 之间为 1）；bit1 NAK（地址或数据被 NAK） |
| 0x08 | ADDR | RW | 7 位从机地址（bit6:0） |
| 0x0c | DATA | RW | 写：发送一字节；读：接收一字节 |

行为约定：

- 写 CTRL 且 bit0：`i2c_start_transfer(bus, addr, read)`。返回非 0（总线上无此设备）
  → NAK=1、BUSY=0；成功 → BUSY=1、NAK=0。
- 写 DATA：`i2c_send()` 返回非 0 → NAK=1。
- 读 DATA：返回 `i2c_recv()` 的结果。
- 写 CTRL 且 bit1：`i2c_end_transfer()`，BUSY=0。
- 写 CTRL 同时置 START 和 STOP 时，先 START 后 STOP。
- 设备 reset：CTRL/STATUS/ADDR/DATA 清零。

## 5. QEMU 侧设计

### 5.1 新文件 `hw/i2c/quard_i2c.c`

- 类型：`TYPE_QUARD_I2C "quard-i2c"`，`SysBusDevice`。
- 状态：`MemoryRegion iomem`、`I2CBus *bus`、`uint32_t ctrl/status/addr/data`、
  `bool active`、`bool nak`。
- `realize`：
  - `memory_region_init_io(&s->iomem, OBJECT(s), &quard_i2c_ops, s, "quard-i2c", 0x1000)`
  - `sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->iomem)`
  - `s->bus = i2c_init_bus(DEVICE(s), "i2c")`
- `DeviceClass.reset` 指向私有 reset 函数（QEMU 8.0 仍支持 `dc->reset`）。
- `MemoryRegionOps`：小端、min/max access size 均为 4。

### 5.2 板级接入 `hw/riscv/quard_star.c`

包含头文件 `hw/i2c/i2c.h`、`hw/nvram/eeprom_at24c.h`，在 GPIO 初始化之后：

```c
DeviceState *i2c_dev = sysbus_create_simple("quard-i2c", 0x10006000, NULL);
at24c_eeprom_init(I2C_BUS(qdev_get_child_bus(i2c_dev, "i2c")), 0x50, 256);
```

### 5.3 构建系统

1. `hw/i2c/Kconfig`：

   ```text
   config QUARD_I2C
       bool
       select I2C
   ```

2. `hw/i2c/meson.build`：

   ```meson
   i2c_ss.add(when: 'CONFIG_QUARD_I2C', if_true: files('quard_i2c.c'))
   ```

3. `hw/riscv/Kconfig` 的 `config QUARD_STAR` 增加：

   ```text
   select QUARD_I2C
   select AT24C
   ```

`build/build.ninja` 的 `REGENERATE_BUILD` 规则已依赖所有 Kconfig 文件，修改后
`ninja` 会自动重跑 meson，无需手动 reconfigure。

### 5.4 已知限制

QEMU 8.0 的 `i2c_start_transfer()` 在总线已忙时不重新扫描地址（视为对同一从机的
repeated start）。EEPROM 的「写地址指针 + 重复起始读」不受影响；不同从机之间的
重复起始不支持（本设计用不到）。

## 6. 设备树改动

`output/opensbi/quard_star.dts` 与 `output/opensbi/quard_star_linux.dts` 同步修改：

1. `chosen/opensbi-domains` 增加：

   ```dts
   i2c_mem: i2c_mem {
       compatible = "opensbi,domain,memregion";
       base = <0x0 0x10006000>;
       order = <12>;
       mmio;
       devices = <&i2c0>;
   };
   ```

2. `udomain` 的 `regions` 增加 `<&i2c_mem 0x3f>,`。

3. `soc` 增加：

   ```dts
   i2c0: i2c@10006000 {
       compatible = "quard,i2c";
       reg = <0x0 0x10006000 0x0 0x1000>;
       clock-frequency = <100000>;
       #address-cells = <1>;
       #size-cells = <0>;

       eeprom@50 {
           compatible = "quard,eeprom";
           reg = <0x50>;
       };
   };
   ```

原因：PMP 权限由 OpenSBI 冷启动时读取固件 DTB 建立，固件 DTB 的 `udomain` 必须
包含 `i2c_mem`，否则 Linux 访问 0x10006000 会触发 store access fault。Linux DTB
中的 `opensbi-domains` 运行时不再使用，但两份保持同步。

## 7. 内核配置（`linux/linux-6.6.164/.config`）

| 配置项 | 当前 | 目标 | 原因 |
|---|---|---|---|
| `CONFIG_I2C` | m | m（不变） | 保持模块化 |
| `CONFIG_I2C_CHARDEV` | 未开 | m | 提供 `/dev/i2c-0`，供 i2c-tools |

不需要 `CONFIG_EEPROM_AT24`（client 自己写）。`CONFIG_I2C=m` 下
`I2C_CHARDEV` 只能为 `m`。

模块加载顺序：`i2c_core` → `i2c_dev` → `quard_i2c` → `quard_eeprom`。

## 8. Linux adapter 驱动 `drivers/quard_i2c/quard_i2c.c`

### 8.1 结构

```c
struct quard_i2c {
    void __iomem *base;
    struct i2c_adapter adap;
};
```

- 平台驱动，`of_match` = `"quard,i2c"`。
- 寄存器偏移/位定义与第 4 节一致。
- 寄存器辅助函数：

  ```c
  static int  quard_i2c_start(struct quard_i2c *priv, u16 addr, bool read);
  static void quard_i2c_stop(struct quard_i2c *priv);
  static int  quard_i2c_send_byte(struct quard_i2c *priv, u8 val);
  static int  quard_i2c_recv_byte(struct quard_i2c *priv, u8 *val);
  ```

  返回 0 成功，`-ENXIO` 表示 NAK。

### 8.2 `master_xfer`

按消息顺序处理，消息之间 repeated start，末尾统一 STOP：

- 对每条 `i2c_msg`：写 ADDR、写 `CTRL = START | (READ if I2C_M_RD)`，检查 NAK；
  逐字节读/写 DATA，每字节检查 NAK。
- 成功返回 `num`；NAK 返回 `-ENXIO`（仍会发 STOP）。

### 8.3 `smbus_xfer`

`functionality` 返回：

```c
I2C_FUNC_I2C | I2C_FUNC_SMBUS_QUICK | I2C_FUNC_SMBUS_BYTE |
I2C_FUNC_SMBUS_BYTE_DATA | I2C_FUNC_SMBUS_WORD_DATA |
I2C_FUNC_SMBUS_I2C_BLOCK
```

按 `size` 分支：

| size | 写 | 读 |
|---|---|---|
| `I2C_SMBUS_QUICK` | START(写) + STOP | START(读) + STOP |
| `I2C_SMBUS_BYTE` | START + 发 `data->byte` + STOP | START(读) + 收 1 字节 + STOP |
| `I2C_SMBUS_BYTE_DATA` | START + command + `data->byte` + STOP | START + command + repeated START(读) + 收 1 字节 + STOP |
| `I2C_SMBUS_WORD_DATA` | START + command + 低字节 + 高字节 + STOP | START + command + repeated START(读) + 收 2 字节（低在前） + STOP |
| `I2C_SMBUS_I2C_BLOCK_DATA` | START + command + `block[1..n]` + STOP | START + command + repeated START(读) + 收 `block[0]` 字节 + STOP |

其他 `size` 返回 `-EOPNOTSUPP`（`functionality` 未声明，core 不会调用）。

### 8.4 probe / remove

```c
priv->base = devm_platform_ioremap_resource(pdev, 0);
i2c_set_adapdata(&priv->adap, priv);
priv->adap.owner       = THIS_MODULE;
priv->adap.algo        = &quard_i2c_algo;
priv->adap.dev.parent  = &pdev->dev;
priv->adap.dev.of_node = pdev->dev.of_node;   /* 触发 of_i2c_register_devices */
strscpy(priv->adap.name, "quard-i2c", sizeof(priv->adap.name));
ret = i2c_add_adapter(&priv->adap);
```

`remove`：`i2c_del_adapter(&priv->adap)`。

`dev.of_node` 必须设置：`i2c_register_adapter()` 内部调用
`of_i2c_register_devices(adap)`，DT 子节点 `eeprom@50` 才会实例化为
`i2c_client` 并匹配 `quard,eeprom` 驱动。

## 9. Linux client 驱动 `drivers/quard_eeprom/quard_eeprom.c`

- `i2c_driver`，`of_match` = `"quard,eeprom"`。
- `probe`：
  - `i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA)`
  - `devm_device_add_group(&client->dev, &quard_eeprom_group)`
- sysfs 属性 `eeprom`（RW）：
  - 读：i = 0..255 循环 `i2c_smbus_read_byte_data(client, i)`，每 16 字节一行，
    行首带 4 位十六进制偏移。
  - 写：接受空白分隔或连续的十六进制字节串，长度 1..256 字节；解析后逐字节
    `i2c_smbus_write_byte_data(client, i, val)`。非法输入返回 `-EINVAL`，
    读写失败返回 `-EIO`。
- 驱动路径：`/sys/bus/i2c/devices/0-0050/eeprom`（总线号以 `i2cdetect -l` 为准）。

## 10. 构建与 rootfs 集成

### 10.1 构建顺序

1. QEMU：新增设备文件 + 3 处构建文件修改，
   `cd qemu-8.0.0/build && ninja -j$(nproc) && ninja install`。
2. DTB：两份 DTS 重新 `dtc`，16KB padding 后写入 `fw_uboot.bin`：
   - 固件 DTB → 偏移 0x81000（seek=516）
   - Linux DTB → 偏移 0x86000（seek=536）
3. 内核模块：`CONFIG_I2C_CHARDEV=m` 后执行
   `make ARCH=riscv CROSS_COMPILE=... modules`，得到 `drivers/i2c/i2c-dev.ko`
   （`i2c-core.ko` 已存在）。Image 不变。
4. 两个外部模块：
   `cd drivers/quard_i2c && make`、`cd drivers/quard_eeprom && make`。
   Makefile 沿用 `quard_scratch` 的固定写法（`obj-m`、`KDIR ?=`、
   `ARCH := riscv`、`CROSS_COMPILE := ...`）。
5. Buildroot：
   - 配置 `BR2_PACKAGE_BUSYBOX_SHOW_OTHERS=y`（i2c-tools 的可见性前提），
     再开 `BR2_PACKAGE_I2C_TOOLS=y`；
   - overlay 新增模块：
     - `rootfs-overlay/lib/modules/6.6.164/kernel/drivers/i2c/i2c-core.ko`
     - `rootfs-overlay/lib/modules/6.6.164/kernel/drivers/i2c/i2c-dev.ko`
     - `rootfs-overlay/lib/modules/6.6.164/extra/quard_i2c.ko`
     - `rootfs-overlay/lib/modules/6.6.164/extra/quard_eeprom.ko`
   - `make -j$(nproc)` 后替换 `output/rootfs.ext4`。

### 10.2 机内加载

Buildroot 的 BusyBox 已启用 `depmod`/`modprobe`/`insmod`/`lsmod`：

```sh
depmod
modprobe i2c_core
modprobe i2c_dev
modprobe quard_i2c
modprobe quard_eeprom
```

注意 BusyBox `depmod` 不支持 `-a`；直接运行即可。模块名使用下划线形式。

## 11. 验证清单

| # | 命令 | 通过标准 |
|---|---|---|
| 1 | `i2cdetect -l` | 出现 `i2c-0  i2c  quard-i2c` |
| 2 | `i2cdetect -y 0` | 0x50 显示 `UU`，其余地址 `--` |
| 3 | `ls /sys/bus/i2c/devices/0-0050/` | 存在 `eeprom` 属性 |
| 4 | `cat .../eeprom` | 256 字节十六进制，初始全 00 |
| 5 | `echo 00112233445566778899aabbccddeeff > .../eeprom` 后 `cat` | 前 16 字节与写入一致 |
| 6 | `i2cget -f -y 0 0x50 0x00` | `0x00` |
| 7 | `i2cset -f -y 0 0x50 0x10 0xab; i2cget -f -y 0 0x50 0x10` | `0xab` |
| 8 | `i2cget -f -y 0 0x51 0x00` | 报错（ENXIO / Remote I/O error） |
| 9 | `dmesg` | adapter 注册、client 绑定 0x50 成功 |
| 10 | `i2cdump -f -y 0 0x50` | 读回与 sysfs 写入一致 |

第 6/7/8/10 项必须带 `-f`：client 驱动绑定在 0x50 后，i2c-dev 默认的
`I2C_SLAVE` 会返回 `-EBUSY`；`-f`（force）跳过该检查，直接走 `master_xfer`。

## 12. 风险与已知限制

1. **固件 DTB 漏改** → Linux 访问 0x10006000 触发 store access fault；两份 DTB
   必须同步。
2. **`dev.of_node` 未设置** → adapter 注册成功但 client 不会被创建，sysfs 无
   `0-0050` 目录。
3. **模块加载顺序** → `i2c_core`/`i2c_dev` 未加载时，外部模块 `insmod`/`modprobe`
   报 unknown symbol。
4. **depmod 未执行** → `modprobe` 找不到模块；BusyBox `depmod` 不带 `-a`。
5. **i2c-tools 不可见** → 需先开 `BR2_PACKAGE_BUSYBOX_SHOW_OTHERS`。
6. **EEPROM 掉电丢失** → QEMU at24c 是内存模型；需要持久化时给模型挂 256 字节
   backing 文件（后续扩展）。
7. **NAK 判定** → 驱动对任意 NAK 返回 `-ENXIO`；对 EEPROM 场景足够，其他从机
   的「末字节 NAK」语义未特判。

## 13. 实施顺序（概要）

1. QEMU 设备 + 构建系统 → 编译 QEMU。
2. DTB 两份 → 重新打包 `fw_uboot.bin`。
3. 内核 `CONFIG_I2C_CHARDEV=m` + `make modules`。
4. adapter 驱动 → 编译。
5. client 驱动 → 编译。
6. Buildroot 配置 + overlay 模块 → 重建 rootfs。
7. 启动验证（第 11 节逐项）。

每步的具体代码与命令由实施计划给出。
