// SPDX-License-Identifier: GPL-2.0
/*
 * /dev/dma_heap/system compatibility node backed by the MTK ION multimedia heap.
 *
 * MTK's 4.14 ION implementation uses the old allocation ABI and rejects the
 * dma-heap heap-query ioctl.  PanVK normally allocates exportable BOs from a
 * dma-heap; without one, its BOs have no dma-buf fd and compositors cannot
 * import them.  This small shim exposes the new dma-heap allocation ioctl to
 * Linux (glibc) containers and implements it with the kernel ION API.
 *
 * The multimedia heap is required: MediaTek's kbase import path configures
 * the ION handle for the M4U GPU port with ION_MM_CONFIG_BUFFER, and MTK ION
 * rejects that ioctl for system-heap buffers.  The resulting import failure
 * surfaces in userspace as KBASE_IOCTL_MEM_IMPORT returning ENOMEM.
 */

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/dma-buf.h>
#include <linux/fcntl.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <uapi/linux/dma-heap.h>

#include "ion.h"
#include "ion_priv.h"
#include "mtk/mtk_ion.h"

static dev_t ion_dma_heap_devt;
static struct cdev ion_dma_heap_cdev;
static struct class *ion_dma_heap_class;

static int ion_dma_heap_open(struct inode *inode, struct file *file)
{
	struct ion_client *client;

	if (!g_ion_device)
		return -ENODEV;

	client = ion_client_create(g_ion_device, "dma_heap");
	if (IS_ERR_OR_NULL(client))
		return client ? PTR_ERR(client) : -ENOMEM;

	file->private_data = client;
	return nonseekable_open(inode, file);
}

static int ion_dma_heap_release(struct inode *inode, struct file *file)
{
	struct ion_client *client = file->private_data;

	if (client)
		ion_client_destroy(client);
	return 0;
}

static long ion_dma_heap_ioctl(struct file *file, unsigned int cmd,
			       unsigned long arg)
{
	struct dma_heap_allocation_data data;
	struct ion_client *client = file->private_data;
	struct ion_handle *handle;
	int fd;

	if (cmd != DMA_HEAP_IOCTL_ALLOC)
		return -ENOTTY;

	if (copy_from_user(&data, (void __user *)arg, sizeof(data)))
		return -EFAULT;

	if (data.fd || data.heap_flags || !data.len)
		return -EINVAL;

	handle = ion_alloc(client, PAGE_ALIGN(data.len), PAGE_SIZE,
			   ION_HEAP_MULTIMEDIA_MASK, ION_FLAG_CACHED);
	if (IS_ERR_OR_NULL(handle))
		return handle ? PTR_ERR(handle) : -ENOMEM;

	fd = ion_share_dma_buf_fd(client, handle);
	ion_free(client, handle);
	if (fd < 0)
		return fd;

	data.fd = fd;
	if (copy_to_user((void __user *)arg, &data, sizeof(data)))
		return -EFAULT;

	return 0;
}

static const struct file_operations ion_dma_heap_fops = {
	.owner		= THIS_MODULE,
	.open		= ion_dma_heap_open,
	.release	= ion_dma_heap_release,
	.unlocked_ioctl	= ion_dma_heap_ioctl,
};

static char *ion_dma_heap_devnode(struct device *dev, umode_t *mode)
{
	return kasprintf(GFP_KERNEL, "dma_heap/%s", dev_name(dev));
}

static int __init ion_dma_heap_init(void)
{
	struct device *dev;
	int ret;

	ret = alloc_chrdev_region(&ion_dma_heap_devt, 0, 1, "dma_heap");
	if (ret)
		return ret;

	cdev_init(&ion_dma_heap_cdev, &ion_dma_heap_fops);
	ion_dma_heap_cdev.owner = THIS_MODULE;

	ret = cdev_add(&ion_dma_heap_cdev, ion_dma_heap_devt, 1);
	if (ret)
		goto err_region;

	ion_dma_heap_class = class_create(THIS_MODULE, "dma_heap");
	if (IS_ERR(ion_dma_heap_class)) {
		ret = PTR_ERR(ion_dma_heap_class);
		goto err_cdev;
	}
	ion_dma_heap_class->devnode = ion_dma_heap_devnode;

	dev = device_create(ion_dma_heap_class, NULL, ion_dma_heap_devt,
			    NULL, "system");
	if (IS_ERR(dev)) {
		ret = PTR_ERR(dev);
		goto err_class;
	}

	return 0;

err_class:
	class_destroy(ion_dma_heap_class);
err_cdev:
	cdev_del(&ion_dma_heap_cdev);
err_region:
	unregister_chrdev_region(ion_dma_heap_devt, 1);
	return ret;
}
late_initcall(ion_dma_heap_init);

MODULE_AUTHOR("Droidspaces compatibility shim");
MODULE_DESCRIPTION("ION-backed /dev/dma_heap/system for MTK 4.14 containers");
MODULE_LICENSE("GPL v2");
