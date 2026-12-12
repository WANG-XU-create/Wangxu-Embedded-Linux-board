// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/gpio/driver.h>
#include <linux/io.h>
#include <linux/of.h>

#define QUARD_GPIO_DIR     0x00
#define QUARD_GPIO_OUT     0x04
#define QUARD_GPIO_IN      0x08
#define QUARD_GPIO_NGPIOS  32

struct quard_gpio {
    void __iomem *base;
    struct gpio_chip gc;
};

static int quard_gpio_direction_input(struct gpio_chip *gc,
                                      unsigned int offset)
{
    struct quard_gpio *priv = gpiochip_get_data(gc);
    u32 val = readl(priv->base + QUARD_GPIO_DIR);

    val &= ~BIT(offset);
    writel(val, priv->base + QUARD_GPIO_DIR);
    return 0;
}

static int quard_gpio_direction_output(struct gpio_chip *gc,
                                       unsigned int offset, int value)
{
    struct quard_gpio *priv = gpiochip_get_data(gc);
    u32 val;

    val = readl(priv->base + QUARD_GPIO_OUT);
    if (value)
        val |= BIT(offset);
    else
        val &= ~BIT(offset);
    writel(val, priv->base + QUARD_GPIO_OUT);

    val = readl(priv->base + QUARD_GPIO_DIR);
    val |= BIT(offset);
    writel(val, priv->base + QUARD_GPIO_DIR);
    return 0;
}

static int quard_gpio_get(struct gpio_chip *gc, unsigned int offset)
{
    struct quard_gpio *priv = gpiochip_get_data(gc);

    return !!(readl(priv->base + QUARD_GPIO_IN) & BIT(offset));
}

static void quard_gpio_set(struct gpio_chip *gc, unsigned int offset,
                           int value)
{
    struct quard_gpio *priv = gpiochip_get_data(gc);
    u32 val = readl(priv->base + QUARD_GPIO_OUT);

    if (value)
        val |= BIT(offset);
    else
        val &= ~BIT(offset);
    writel(val, priv->base + QUARD_GPIO_OUT);
}

static int quard_gpio_get_direction(struct gpio_chip *gc,
                                    unsigned int offset)
{
    struct quard_gpio *priv = gpiochip_get_data(gc);

    if (readl(priv->base + QUARD_GPIO_DIR) & BIT(offset))
        return GPIO_LINE_DIRECTION_OUT;
    return GPIO_LINE_DIRECTION_IN;
}

static int quard_gpio_probe(struct platform_device *pdev)
{
    struct quard_gpio *priv;
    struct gpio_chip *gc;
    int ret;

    priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
    if (!priv)
        return -ENOMEM;

    priv->base = devm_platform_ioremap_resource(pdev, 0);
    if (IS_ERR(priv->base))
        return PTR_ERR(priv->base);

    gc = &priv->gc;
    gc->label = "quard-gpio";
    gc->parent = &pdev->dev;
    gc->owner = THIS_MODULE;
    gc->base = -1;
    gc->ngpio = QUARD_GPIO_NGPIOS;
    gc->direction_input = quard_gpio_direction_input;
    gc->direction_output = quard_gpio_direction_output;
    gc->get = quard_gpio_get;
    gc->set = quard_gpio_set;
    gc->get_direction = quard_gpio_get_direction;

    platform_set_drvdata(pdev, priv);

    ret = devm_gpiochip_add_data(&pdev->dev, gc, priv);
    if (ret) {
        dev_err(&pdev->dev, "failed to add gpiochip: %d\n", ret);
        return ret;
    }

    dev_info(&pdev->dev, "Quard-Star GPIO controller registered, %d lines\n",
             gc->ngpio);
    return 0;
}

static const struct of_device_id quard_gpio_of_match[] = {
    { .compatible = "quard,gpio" },
    { }
};
MODULE_DEVICE_TABLE(of, quard_gpio_of_match);

static struct platform_driver quard_gpio_driver = {
    .probe = quard_gpio_probe,
    .driver = {
        .name = "quard-gpio",
        .of_match_table = quard_gpio_of_match,
    },
};
module_platform_driver(quard_gpio_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Wang Xu");
MODULE_DESCRIPTION("Quard-Star GPIO controller driver");