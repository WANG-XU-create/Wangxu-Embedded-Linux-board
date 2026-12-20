// SPDX-License-Identifier: GPL-2.0
/*
 * Quard-Star 24C02 EEPROM 客户端驱动（内置进内核）
 *
 * 子系统角色（drivers/misc/eeprom/）：
 *   这是 I2C 子系统上层的「客户端（client）驱动」，驱动挂在 I2C 总线上的具体芯片。
 *   - 向下：只调用 i2c-core 提供的 i2c_smbus_read/write_byte_data()，不直接碰硬件；
 *           实际传输由适配器驱动（i2c-quard.c 的 smbus_xfer）完成，两层通过 i2c-core 解耦；
 *   - 向上：通过 DEVICE_ATTR_RW(eeprom) 暴露 sysfs 属性
 *           /sys/bus/i2c/devices/0-0050/eeprom，读写 256 字节存储；
 *   - 注册：quard_eeprom_driver 与 DT 节点 compatible = "quard,eeprom" 匹配后 probe。
 *
 * 本文件编译进内核镜像（CONFIG_EEPROM_QUARD=y），由 builtin_i2c_driver() 启动时自动注册。
 */
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/sysfs.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/ctype.h>
#include <linux/hex.h>

#define QUARD_EEPROM_SIZE   256
#define QUARD_EEPROM_LINE   16

struct quard_eeprom {
    struct i2c_client *client;
};

/* sysfs 读回调：逐字节读出 256B EEPROM，按 16 字节一行格式化输出。 */
static ssize_t eeprom_show(struct device *dev, struct device_attribute *attr,
                           char *buf)
{
    struct quard_eeprom *priv = dev_get_drvdata(dev);
    int i, val, off = 0;

    for (i = 0; i < QUARD_EEPROM_SIZE; i++) {
        if (i % QUARD_EEPROM_LINE == 0)
            off += sysfs_emit_at(buf, off, "%04x:", i);

        val = i2c_smbus_read_byte_data(priv->client, i);
        if (val < 0) {
            dev_err(dev, "read byte %d failed: %d\n", i, val);
            return -EIO;
        }

        off += sysfs_emit_at(buf, off, " %02x", val);

        if (i % QUARD_EEPROM_LINE == QUARD_EEPROM_LINE - 1)
            off += sysfs_emit_at(buf, off, "\n");
    }

    return off;
}

/* sysfs 写回调：解析用户输入的十六进制字节串（空白分隔），逐字节写入 EEPROM。 */
static ssize_t eeprom_store(struct device *dev, struct device_attribute *attr,
                            const char *buf, size_t count)
{
    struct quard_eeprom *priv = dev_get_drvdata(dev);
    u8 bytes[QUARD_EEPROM_SIZE];
    char *kbuf;
    size_t len = 0;
    int i, ret = count;
    const char *p;

    kbuf = kstrndup(buf, count, GFP_KERNEL);
    if (!kbuf)
        return -ENOMEM;

    p = kbuf;
    while (*p) {
        int hi, lo;

        if (isspace((unsigned char)*p)) {
            p++;
            continue;
        }

        if (!isxdigit((unsigned char)*p)) {
            ret = -EINVAL;
            goto out;
        }
        hi = hex_to_bin(*p++);

        if (!*p || !isxdigit((unsigned char)*p) || len == QUARD_EEPROM_SIZE) {
            ret = -EINVAL;
            goto out;
        }
        lo = hex_to_bin(*p++);

        bytes[len++] = (hi << 4) | lo;
    }

    for (i = 0; i < len; i++) {
        if (i2c_smbus_write_byte_data(priv->client, i, bytes[i]) < 0) {
            dev_err(dev, "write byte %d failed\n", i);
            ret = -EIO;
            goto out;
        }
    }

out:
    kfree(kbuf);
    return ret;
}

static DEVICE_ATTR_RW(eeprom);

static struct attribute *quard_eeprom_attrs[] = {
    &dev_attr_eeprom.attr,
    NULL,
};

static const struct attribute_group quard_eeprom_group = {
    .attrs = quard_eeprom_attrs,
};

/*
 * i2c_driver.probe：i2c-core 创建 i2c_client 并匹配到本驱动后调用。
 * 先确认适配器支持 SMBUS_BYTE_DATA，再注册 sysfs 属性组。
 */
static int quard_eeprom_probe(struct i2c_client *client)
{
    struct quard_eeprom *priv;

    if (!i2c_check_functionality(client->adapter,
                                 I2C_FUNC_SMBUS_BYTE_DATA))
        return -EOPNOTSUPP;

    priv = devm_kzalloc(&client->dev, sizeof(*priv), GFP_KERNEL);
    if (!priv)
        return -ENOMEM;

    priv->client = client;
    i2c_set_clientdata(client, priv);

    return devm_device_add_group(&client->dev, &quard_eeprom_group);
}

static const struct of_device_id quard_eeprom_of_match[] = {
    { .compatible = "quard,eeprom" },
    { }
};
MODULE_DEVICE_TABLE(of, quard_eeprom_of_match);

static struct i2c_driver quard_eeprom_driver = {
    .driver = {
        .name = "quard_eeprom",
        .of_match_table = quard_eeprom_of_match,
    },
    .probe = quard_eeprom_probe,
};
/* 内置 i2c 客户端驱动：启动时自动 i2c_add_driver()，无需 modprobe。 */
builtin_i2c_driver(quard_eeprom_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Wang Xu");
MODULE_DESCRIPTION("Quard-Star 24C02 EEPROM client driver");