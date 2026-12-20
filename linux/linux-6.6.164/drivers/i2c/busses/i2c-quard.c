// SPDX-License-Identifier: GPL-2.0
/*
 * Quard-Star I2C 主机控制器驱动（内置进内核）
 *
 * 子系统角色（drivers/i2c/busses/）：
 *   这是 I2C 子系统最底层的「适配器（adapter）驱动」，负责驱动一颗 I2C 控制器硬件。
 *   - 向下：读写 QEMU quard-i2c 的 MMIO 寄存器（基址 0x10006000），完成 START/数据/STOP；
 *   - 向上：实现 struct i2c_algorithm（master_xfer / smbus_xfer / functionality），
 *           由 i2c-core 调用，为挂在总线上的 i2c_client 驱动（如 quard_eeprom）提供传输服务；
 *   - 注册：probe() 中 i2c_add_adapter() 把 adapter 注册到 i2c 核心，i2c 核心随后扫描
 *           DT 子节点（eeprom@50）并创建对应的 i2c_client。
 *
 * 本文件编译进内核镜像（CONFIG_I2C_QUARD=y），由 builtin_platform_driver() 在启动时
 * 自动注册，不再作为外部模块加载，因此不会给内核带来 out-of-tree taint。
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/i2c.h>
#include <linux/err.h>
#include <linux/string.h>

#define QUARD_I2C_CTRL          0x00
#define QUARD_I2C_STATUS        0x04
#define QUARD_I2C_ADDR          0x08
#define QUARD_I2C_DATA          0x0c

#define QUARD_I2C_CTRL_START    BIT(0)
#define QUARD_I2C_CTRL_STOP     BIT(1)
#define QUARD_I2C_CTRL_READ     BIT(2)

#define QUARD_I2C_STATUS_BUSY   BIT(0)
#define QUARD_I2C_STATUS_NAK    BIT(1)

/*
 * 驱动私有数据：base 是控制器寄存器映射地址，adap 是注册给 i2c-core 的适配器对象。
 * i2c-core 只认 adap；在回调里通过 i2c_get_adapdata() 反查回本结构体。
 */
struct quard_i2c {
    void __iomem *base;
    struct i2c_adapter adap;
};

static int quard_i2c_start(struct quard_i2c *priv, u16 addr, bool read)
{
    writel(addr & 0x7f, priv->base + QUARD_I2C_ADDR);
    writel(QUARD_I2C_CTRL_START | (read ? QUARD_I2C_CTRL_READ : 0),
           priv->base + QUARD_I2C_CTRL);

    if (readl(priv->base + QUARD_I2C_STATUS) & QUARD_I2C_STATUS_NAK)
        return -ENXIO;

    return 0;
}

static void quard_i2c_stop(struct quard_i2c *priv)
{
    writel(QUARD_I2C_CTRL_STOP, priv->base + QUARD_I2C_CTRL);
}

static int quard_i2c_send_byte(struct quard_i2c *priv, u8 val)
{
    writel(val, priv->base + QUARD_I2C_DATA);

    if (readl(priv->base + QUARD_I2C_STATUS) & QUARD_I2C_STATUS_NAK)
        return -ENXIO;

    return 0;
}

static int quard_i2c_recv_byte(struct quard_i2c *priv, u8 *val)
{
    *val = readl(priv->base + QUARD_I2C_DATA) & 0xff;
    return 0;
}

/*
 * i2c_algorithm.master_xfer 回调：一次处理 num 条 i2c_msg（可读可写）。
 * 返回值约定：成功返回已处理的 msg 条数 num，失败返回负错误码。
 * 这是 i2c_transfer() 走的标准 I2C 传输路径。
 */
static int quard_i2c_xfer(struct i2c_adapter *adap, struct i2c_msg *msgs,
                          int num)
{
    struct quard_i2c *priv = i2c_get_adapdata(adap);
    int i, j, ret = 0;

    for (i = 0; i < num; i++) {
        struct i2c_msg *msg = &msgs[i];
        bool read = !!(msg->flags & I2C_M_RD);

        ret = quard_i2c_start(priv, msg->addr, read);
        if (ret)
            break;

        for (j = 0; j < msg->len; j++) {
            if (read)
                ret = quard_i2c_recv_byte(priv, &msg->buf[j]);
            else
                ret = quard_i2c_send_byte(priv, msg->buf[j]);
            if (ret)
                goto out;
        }
    }

out:
    quard_i2c_stop(priv);
    return ret ? ret : num;
}

/*
 * i2c_algorithm.smbus_xfer 回调：SMBus 风格的传输。
 * i2c-core 的 i2c_smbus_xfer() 会优先调用它（若提供），否则用 master_xfer 模拟；
 * quard_eeprom 里的 i2c_smbus_read/write_byte_data() 最终就走这里。
 */
static s32 quard_i2c_smbus_xfer(struct i2c_adapter *adap, u16 addr,
                                unsigned short flags, char read_write,
                                u8 command, int size,
                                union i2c_smbus_data *data)
{
    struct quard_i2c *priv = i2c_get_adapdata(adap);
    bool read = (read_write == I2C_SMBUS_READ);
    int i, len, ret = 0;

    switch (size) {
    case I2C_SMBUS_QUICK:
        ret = quard_i2c_start(priv, addr, read);
        break;

    case I2C_SMBUS_BYTE:
        if (read) {
            ret = quard_i2c_start(priv, addr, true);
            if (!ret)
                ret = quard_i2c_recv_byte(priv, &data->byte);
        } else {
            ret = quard_i2c_start(priv, addr, false);
            if (!ret)
                ret = quard_i2c_send_byte(priv, data->byte);
        }
        break;

    case I2C_SMBUS_BYTE_DATA:
        if (read) {
            u8 val;

            ret = quard_i2c_start(priv, addr, false);
            if (!ret)
                ret = quard_i2c_send_byte(priv, command);
            if (!ret)
                ret = quard_i2c_start(priv, addr, true);
            if (!ret) {
                ret = quard_i2c_recv_byte(priv, &val);
                data->byte = val;
            }
        } else {
            ret = quard_i2c_start(priv, addr, false);
            if (!ret)
                ret = quard_i2c_send_byte(priv, command);
            if (!ret)
                ret = quard_i2c_send_byte(priv, data->byte);
        }
        break;

    case I2C_SMBUS_WORD_DATA:
        if (read) {
            u8 lo, hi;

            ret = quard_i2c_start(priv, addr, false);
            if (!ret)
                ret = quard_i2c_send_byte(priv, command);
            if (!ret)
                ret = quard_i2c_start(priv, addr, true);
            if (!ret)
                ret = quard_i2c_recv_byte(priv, &lo);
            if (!ret)
                ret = quard_i2c_recv_byte(priv, &hi);
            if (!ret)
                data->word = lo | (hi << 8);
        } else {
            ret = quard_i2c_start(priv, addr, false);
            if (!ret)
                ret = quard_i2c_send_byte(priv, command);
            if (!ret)
                ret = quard_i2c_send_byte(priv, data->word & 0xff);
            if (!ret)
                ret = quard_i2c_send_byte(priv, (data->word >> 8) & 0xff);
        }
        break;

    case I2C_SMBUS_I2C_BLOCK_DATA:
        len = data->block[0];
        if (len > I2C_SMBUS_BLOCK_MAX)
            return -EINVAL;

        if (read) {
            ret = quard_i2c_start(priv, addr, false);
            if (!ret)
                ret = quard_i2c_send_byte(priv, command);
            if (!ret)
                ret = quard_i2c_start(priv, addr, true);
            for (i = 0; !ret && i < len; i++)
                ret = quard_i2c_recv_byte(priv, &data->block[i + 1]);
        } else {
            ret = quard_i2c_start(priv, addr, false);
            if (!ret)
                ret = quard_i2c_send_byte(priv, command);
            for (i = 0; !ret && i < len; i++)
                ret = quard_i2c_send_byte(priv, data->block[i + 1]);
        }
        break;

    default:
        return -EOPNOTSUPP;
    }

    quard_i2c_stop(priv);
    return ret;
}

/* 声明本适配器支持的传输协议集合，i2c_check_functionality() 依赖它做能力判断。 */
static u32 quard_i2c_func(struct i2c_adapter *adap)
{
    return I2C_FUNC_I2C | I2C_FUNC_SMBUS_QUICK | I2C_FUNC_SMBUS_BYTE |
           I2C_FUNC_SMBUS_BYTE_DATA | I2C_FUNC_SMBUS_WORD_DATA |
           I2C_FUNC_SMBUS_I2C_BLOCK;
}

static const struct i2c_algorithm quard_i2c_algo = {
    .master_xfer   = quard_i2c_xfer,
    .smbus_xfer    = quard_i2c_smbus_xfer,
    .functionality = quard_i2c_func,
};

/*
 * platform_driver.probe：设备与驱动匹配成功后被 platform 总线调用。
 * 流程：分配私有数据 → ioremap 寄存器 → 填 i2c_adapter → i2c_add_adapter() 注册。
 */
static int quard_i2c_probe(struct platform_device *pdev)
{
    struct quard_i2c *priv;
    int ret;

    priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
    if (!priv)
        return -ENOMEM;

    priv->base = devm_platform_ioremap_resource(pdev, 0);
    if (IS_ERR(priv->base))
        return PTR_ERR(priv->base);

    i2c_set_adapdata(&priv->adap, priv);
    priv->adap.owner = THIS_MODULE;
    priv->adap.algo = &quard_i2c_algo;
    priv->adap.dev.parent = &pdev->dev;
    priv->adap.dev.of_node = pdev->dev.of_node;
    strscpy(priv->adap.name, "quard-i2c", sizeof(priv->adap.name));

    ret = i2c_add_adapter(&priv->adap);
    if (ret) {
        dev_err(&pdev->dev, "failed to add i2c adapter: %d\n", ret);
        return ret;
    }

    platform_set_drvdata(pdev, priv);
    dev_info(&pdev->dev, "Quard-Star I2C adapter registered\n");
    return 0;
}

static int quard_i2c_remove(struct platform_device *pdev)
{
    struct quard_i2c *priv = platform_get_drvdata(pdev);

    i2c_del_adapter(&priv->adap);
    return 0;
}

static const struct of_device_id quard_i2c_of_match[] = {
    { .compatible = "quard,i2c" },
    { }
};
MODULE_DEVICE_TABLE(of, quard_i2c_of_match);

/*
 * 平台驱动：匹配 platform bus 上的 "quard,i2c" 设备节点。
 * 内置驱动使用 builtin_platform_driver()，启动时自动注册（device_initcall）。
 */
static struct platform_driver quard_i2c_driver = {
    .probe = quard_i2c_probe,
    .remove = quard_i2c_remove,
    .driver = {
        .name = "quard-i2c",
        .of_match_table = quard_i2c_of_match,
    },
};
builtin_platform_driver(quard_i2c_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Wang Xu");
MODULE_DESCRIPTION("Quard-Star I2C adapter driver");