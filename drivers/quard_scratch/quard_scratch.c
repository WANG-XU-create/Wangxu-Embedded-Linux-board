// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/device.h>
#include <linux/sysfs.h>
#include <linux/kstrtox.h>

#define QUARD_SCRATCH_VERSION  0x00
#define QUARD_SCRATCH_REG      0x04

struct quard_scratch {
    void __iomem *base;
};

static ssize_t version_show(struct device *dev,
                            struct device_attribute *attr, char *buf)
{
    struct quard_scratch *priv = dev_get_drvdata(dev);

    return sysfs_emit(buf, "0x%08x\n",
                      readl(priv->base + QUARD_SCRATCH_VERSION));
}
static DEVICE_ATTR_RO(version);

static ssize_t scratch_show(struct device *dev,
                            struct device_attribute *attr, char *buf)
{
    struct quard_scratch *priv = dev_get_drvdata(dev);

    return sysfs_emit(buf, "0x%08x\n",
                      readl(priv->base + QUARD_SCRATCH_REG));
}

static ssize_t scratch_store(struct device *dev,
                             struct device_attribute *attr,
                             const char *buf, size_t count)
{
    struct quard_scratch *priv = dev_get_drvdata(dev);
    unsigned int val;
    int ret;

    ret = kstrtouint(buf, 0, &val);
    if (ret)
        return ret;

    writel(val, priv->base + QUARD_SCRATCH_REG);
    return count;
}
static DEVICE_ATTR_RW(scratch);

static struct attribute *quard_scratch_attrs[] = {
    &dev_attr_version.attr,
    &dev_attr_scratch.attr,
    NULL,
};
ATTRIBUTE_GROUPS(quard_scratch);

static int quard_scratch_probe(struct platform_device *pdev)
{
    struct quard_scratch *priv;
    u32 version;

    priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
    if (!priv)
        return -ENOMEM;

    priv->base = devm_platform_ioremap_resource(pdev, 0);
    if (IS_ERR(priv->base))
        return PTR_ERR(priv->base);

    platform_set_drvdata(pdev, priv);

    version = readl(priv->base + QUARD_SCRATCH_VERSION);
    dev_info(&pdev->dev, "Quard-Star scratch version: 0x%08x\n", version);

    return devm_device_add_groups(&pdev->dev, quard_scratch_groups);
}

static int quard_scratch_remove(struct platform_device *pdev)
{
    return 0;
}

static const struct of_device_id quard_scratch_of_match[] = {
    { .compatible = "quard,scratch" },
    { }
};
MODULE_DEVICE_TABLE(of, quard_scratch_of_match);

static struct platform_driver quard_scratch_driver = {
    .probe  = quard_scratch_probe,
    .remove = quard_scratch_remove,
    .driver = {
        .name = "quard-scratch",
        .of_match_table = quard_scratch_of_match,
    },
};
module_platform_driver(quard_scratch_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Wang Xu");
MODULE_DESCRIPTION("Quard-Star scratch MMIO driver");