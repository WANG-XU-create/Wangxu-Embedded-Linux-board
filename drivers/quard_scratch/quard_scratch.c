// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/device.h>
#include <linux/sysfs.h>
#include <linux/kstrtox.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>
#include <linux/interrupt.h>
#include <linux/wait.h>
#include <linux/mutex.h>
#include <linux/atomic.h>
#include <linux/poll.h>
#include <linux/ioctl.h>

#define QUARD_SCRATCH_VERSION      0x00
#define QUARD_SCRATCH_REG          0x04
#define QUARD_SCRATCH_IRQ_STATUS   0x08
#define QUARD_SCRATCH_IRQ_ENABLE   0x0c
#define QUARD_SCRATCH_IRQ_TRIGGER  0x10
#define QUARD_SCRATCH_TIMER_PERIOD  0x14
#define QUARD_SCRATCH_TIMER_ENABLE  0x18
#define QUARD_SCRATCH_TIMER_COUNT   0x1c

#define QUARD_SCRATCH_IOC_MAGIC      'q'
#define QUARD_SCRATCH_IOC_SET_PERIOD _IOW(QUARD_SCRATCH_IOC_MAGIC, 1, __u32)
#define QUARD_SCRATCH_IOC_START      _IO(QUARD_SCRATCH_IOC_MAGIC, 2)
#define QUARD_SCRATCH_IOC_STOP       _IO(QUARD_SCRATCH_IOC_MAGIC, 3)
#define QUARD_SCRATCH_IOC_GET_COUNT  _IOR(QUARD_SCRATCH_IOC_MAGIC, 4, __u32)

struct quard_scratch {
    void __iomem *base;
    int irq;
    struct cdev cdev;
    dev_t devt;
    struct class *class;
    struct device *dev;
    wait_queue_head_t wq;
    atomic_t irq_count;
    u32 last_count;
};

/* ---------- sysfs ---------- */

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

/* ---------- IRQ ---------- */

static irqreturn_t quard_scratch_isr(int irq, void *dev_id)
{
    struct quard_scratch *priv = dev_id;
    u32 status;

    status = readl(priv->base + QUARD_SCRATCH_IRQ_STATUS);
    if (!status)
        return IRQ_NONE;

    /* W1C */
    writel(status, priv->base + QUARD_SCRATCH_IRQ_STATUS);

    atomic_inc(&priv->irq_count);
    wake_up_interruptible(&priv->wq);

    return IRQ_HANDLED;
}

/* ---------- char device ---------- */

static int quard_scratch_open(struct inode *inode, struct file *file)
{
    struct quard_scratch *priv =
        container_of(inode->i_cdev, struct quard_scratch, cdev);

    file->private_data = priv;
    return 0;
}

static ssize_t quard_scratch_read(struct file *file, char __user *buf,
                                  size_t len, loff_t *off)
{
    struct quard_scratch *priv = file->private_data;
    u32 count;
    int ret;

    if (len < sizeof(count))
        return -EINVAL;

    if (file->f_flags & O_NONBLOCK) {
        count = atomic_read(&priv->irq_count);
        if (count == priv->last_count)
            return -EAGAIN;
    } else {
        ret = wait_event_interruptible(priv->wq,
                    atomic_read(&priv->irq_count) != priv->last_count);
        if (ret)
            return ret;
        count = atomic_read(&priv->irq_count);
    }

    priv->last_count = count;

    if (copy_to_user(buf, &count, sizeof(count)))
        return -EFAULT;

    return sizeof(count);
}

static ssize_t quard_scratch_write(struct file *file, const char __user *buf,
                                   size_t len, loff_t *off)
{
    struct quard_scratch *priv = file->private_data;

    /* 任意 write 都触发一次中断 */
    writel(1, priv->base + QUARD_SCRATCH_IRQ_TRIGGER);
    return len;
}

static __poll_t quard_scratch_poll(struct file *file, poll_table *wait)
{
    struct quard_scratch *priv = file->private_data;
    __poll_t mask = 0;

    poll_wait(file, &priv->wq, wait);

    if (atomic_read(&priv->irq_count) != priv->last_count)
        mask |= EPOLLIN | EPOLLRDNORM;

    return mask;
}

static long quard_scratch_ioctl(struct file *file, unsigned int cmd,
                                unsigned long arg)
{
    struct quard_scratch *priv = file->private_data;
    u32 val;

    switch (cmd) {
    case QUARD_SCRATCH_IOC_SET_PERIOD:
        if (get_user(val, (u32 __user *)arg))
            return -EFAULT;
        writel(val, priv->base + QUARD_SCRATCH_TIMER_PERIOD);
        return 0;
    case QUARD_SCRATCH_IOC_START:
        writel(1, priv->base + QUARD_SCRATCH_TIMER_ENABLE);
        return 0;
    case QUARD_SCRATCH_IOC_STOP:
        writel(0, priv->base + QUARD_SCRATCH_TIMER_ENABLE);
        return 0;
    case QUARD_SCRATCH_IOC_GET_COUNT:
        val = readl(priv->base + QUARD_SCRATCH_TIMER_COUNT);
        if (put_user(val, (u32 __user *)arg))
            return -EFAULT;
        return 0;
    default:
        return -ENOTTY;
    }
}

static int quard_scratch_release(struct inode *inode, struct file *file)
{
    return 0;
}

static const struct file_operations quard_scratch_fops = {
    .owner   = THIS_MODULE,
    .open    = quard_scratch_open,
    .read    = quard_scratch_read,
    .write   = quard_scratch_write,
    .poll    = quard_scratch_poll,
    .unlocked_ioctl = quard_scratch_ioctl,
    .release = quard_scratch_release,
};

/* ---------- probe / remove ---------- */

static int quard_scratch_probe(struct platform_device *pdev)
{
    struct quard_scratch *priv;
    int ret;

    priv = devm_kzalloc(&pdev->dev, sizeof(*priv), GFP_KERNEL);
    if (!priv)
        return -ENOMEM;

    priv->base = devm_platform_ioremap_resource(pdev, 0);
    if (IS_ERR(priv->base))
        return PTR_ERR(priv->base);

    priv->irq = platform_get_irq(pdev, 0);
    if (priv->irq < 0)
        return priv->irq;

    init_waitqueue_head(&priv->wq);
    atomic_set(&priv->irq_count, 0);
    priv->last_count = 0;

    platform_set_drvdata(pdev, priv);

    writel(1, priv->base + QUARD_SCRATCH_IRQ_ENABLE);

    ret = devm_request_irq(&pdev->dev, priv->irq, quard_scratch_isr,
                           0, "quard-scratch", priv);
    if (ret) {
        dev_err(&pdev->dev, "request_irq failed: %d\n", ret);
        return ret;
    }

    ret = alloc_chrdev_region(&priv->devt, 0, 1, "quard_scratch");
    if (ret)
        return ret;

    cdev_init(&priv->cdev, &quard_scratch_fops);
    priv->cdev.owner = THIS_MODULE;
    ret = cdev_add(&priv->cdev, priv->devt, 1);
    if (ret)
        goto err_unregister;

    priv->class = class_create("quard_scratch");
    if (IS_ERR(priv->class)) {
        ret = PTR_ERR(priv->class);
        goto err_cdev;
    }

    priv->dev = device_create(priv->class, NULL, priv->devt, NULL,
                              "quard_scratch");
    if (IS_ERR(priv->dev)) {
        ret = PTR_ERR(priv->dev);
        goto err_class;
    }

    ret = devm_device_add_groups(&pdev->dev, quard_scratch_groups);
    if (ret)
        goto err_device;

    dev_info(&pdev->dev, "Quard-Star scratch v3: version=0x%08x irq=%d\n",
             readl(priv->base + QUARD_SCRATCH_VERSION), priv->irq);
    return 0;

err_device:
    device_destroy(priv->class, priv->devt);
err_class:
    class_destroy(priv->class);
err_cdev:
    cdev_del(&priv->cdev);
err_unregister:
    unregister_chrdev_region(priv->devt, 1);
    return ret;
}

static int quard_scratch_remove(struct platform_device *pdev)
{
    struct quard_scratch *priv = platform_get_drvdata(pdev);

    writel(0, priv->base + QUARD_SCRATCH_IRQ_ENABLE);

    device_destroy(priv->class, priv->devt);
    class_destroy(priv->class);
    cdev_del(&priv->cdev);
    unregister_chrdev_region(priv->devt, 1);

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
MODULE_DESCRIPTION("Quard-Star scratch MMIO + IRQ + char device driver");