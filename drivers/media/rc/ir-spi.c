// SPDX-License-Identifier: GPL-2.0
// SPI driven IR LED device driver
//
// Copyright (c) 2016 Samsung Electronics Co., Ltd.
// Copyright (c) Andi Shyti <andi@etezian.org>

#include <linux/bits.h>
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/lirc.h>
#include <linux/math.h>
#include <linux/miscdevice.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/property.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/soc/qcom/vx_rom.h>
#include <linux/spi/spi.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/uaccess.h>

#include <media/rc-core.h>

#define IR_SPI_DRIVER_NAME		"ir-spi"

#define IR_SPI_DEFAULT_FREQUENCY	38000
#define IR_SPI_BITS_PER_PULSE		16

struct ir_spi_data {
	u32 freq;
	bool negated;

	u16 pulse;
	u16 space;

	struct rc_dev *rc;
	struct spi_device *spi;
	struct regulator *regulator;

	struct miscdevice mi;
	struct mutex mi_lock;
	unsigned int mi_abiertos;
	u32 mi_len;
};

/*
 * sweet: /dev/ir_spi, la interfaz de Xiaomi (su drivers/media/rc/ir-spi.c del
 * 4.14). La HAL de MIUI ya trae la señal hecha, bit a bit a 1,92 MHz y en
 * palabras de 32 bits: dice cuántos bytes son (LIRC_SET_SEND_MODE) y los escribe
 * de una vez. Solo con «vortex.miui=1»; en AOSP se usa /dev/lirc0.
 */
#define VX_MI_HZ	1920000
#define VX_MI_MAX	(512 * 1024)	/* 2,2 s de señal */

static int vx_mi_open(struct inode *inode, struct file *file)
{
	struct ir_spi_data *idata = container_of(file->private_data, struct ir_spi_data, mi);

	file->private_data = idata;
	mutex_lock(&idata->mi_lock);
	idata->mi_abiertos++;
	mutex_unlock(&idata->mi_lock);
	return 0;
}

static int vx_mi_release(struct inode *inode, struct file *file)
{
	struct ir_spi_data *idata = file->private_data;

	mutex_lock(&idata->mi_lock);
	if (!--idata->mi_abiertos)
		idata->mi_len = 0;
	mutex_unlock(&idata->mi_lock);
	return 0;
}

static long vx_mi_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ir_spi_data *idata = file->private_data;
	int ret = 0;
	u32 len;

	if (cmd != LIRC_SET_SEND_MODE)
		return -EINVAL;
	if (get_user(len, (u32 __user *)arg))
		return -EFAULT;
	if (len > VX_MI_MAX)
		return -EINVAL;
	mutex_lock(&idata->mi_lock);
	if (idata->mi_len != len && idata->mi_abiertos > 1)
		ret = -EPERM;
	else
		idata->mi_len = len;
	mutex_unlock(&idata->mi_lock);
	return ret;
}

static ssize_t vx_mi_write(struct file *file, const char __user *b, size_t n, loff_t *pos)
{
	struct ir_spi_data *idata = file->private_data;
	struct spi_transfer xfer = {
		.speed_hz = VX_MI_HZ,
		.bits_per_word = 32,
		.len = n,
	};
	void *tx;
	int ret;

	if (!n || n > VX_MI_MAX || n % sizeof(u32))
		return -EINVAL;
	tx = memdup_user(b, n);
	if (IS_ERR(tx))
		return PTR_ERR(tx);
	xfer.tx_buf = tx;

	mutex_lock(&idata->mi_lock);
	if (idata->mi_len && idata->mi_len != n) {
		ret = -EINVAL;
		goto fuera;
	}
	ret = regulator_enable(idata->regulator);
	if (ret)
		goto fuera;
	ret = spi_sync_transfer(idata->spi, &xfer, 1);
	if (ret)
		dev_err(&idata->spi->dev, "sweet MIUI: señal no enviada: %d\n", ret);
	regulator_disable(idata->regulator);
fuera:
	mutex_unlock(&idata->mi_lock);
	kfree(tx);
	return ret ? ret : n;
}

static const struct file_operations vx_mi_fops = {
	.owner		= THIS_MODULE,
	.open		= vx_mi_open,
	.release	= vx_mi_release,
	.write		= vx_mi_write,
	.unlocked_ioctl	= vx_mi_ioctl,
	.compat_ioctl	= compat_ptr_ioctl,
};

static void vx_mi_fuera(void *mi)
{
	misc_deregister(mi);
}

static int vx_mi_probe(struct ir_spi_data *idata)
{
	struct device *dev = &idata->spi->dev;
	int ret;

	if (!vx_rom_miui)
		return 0;
	mutex_init(&idata->mi_lock);
	idata->mi.minor = MISC_DYNAMIC_MINOR;
	idata->mi.name = "ir_spi";
	idata->mi.fops = &vx_mi_fops;
	idata->mi.parent = dev;
	idata->mi.mode = 0660;
	ret = misc_register(&idata->mi);
	if (ret)
		return ret;
	return devm_add_action_or_reset(dev, vx_mi_fuera, &idata->mi);
}

static int ir_spi_tx(struct rc_dev *dev, unsigned int *buffer, unsigned int count)
{
	int i;
	int ret;
	unsigned int len = 0;
	struct ir_spi_data *idata = dev->priv;
	struct spi_transfer xfer;
	u16 *tx_buf;

	/* convert the pulse/space signal to raw binary signal */
	for (i = 0; i < count; i++) {
		buffer[i] = DIV_ROUND_CLOSEST_ULL((u64)buffer[i] * idata->freq,
						  1000000);
		len += buffer[i];
	}

	tx_buf = kmalloc_array(len, sizeof(*tx_buf), GFP_KERNEL);
	if (!tx_buf)
		return -ENOMEM;

	len = 0;
	for (i = 0; i < count; i++) {
		int j;
		u16 val;

		/*
		 * The first value in buffer is a pulse, so that 0, 2, 4, ...
		 * contain a pulse duration. On the contrary, 1, 3, 5, ...
		 * contain a space duration.
		 */
		val = (i % 2) ? idata->space : idata->pulse;
		for (j = 0; j < buffer[i]; j++)
			tx_buf[len++] = val;
	}

	memset(&xfer, 0, sizeof(xfer));

	xfer.speed_hz = idata->freq * IR_SPI_BITS_PER_PULSE;
	xfer.len = len * sizeof(*tx_buf);
	xfer.tx_buf = tx_buf;

	ret = regulator_enable(idata->regulator);
	if (ret)
		goto err_free_tx_buf;

	ret = spi_sync_transfer(idata->spi, &xfer, 1);
	if (ret)
		dev_err(&idata->spi->dev, "unable to deliver the signal\n");

	regulator_disable(idata->regulator);

err_free_tx_buf:

	kfree(tx_buf);

	return ret ? ret : count;
}

static int ir_spi_set_tx_carrier(struct rc_dev *dev, u32 carrier)
{
	struct ir_spi_data *idata = dev->priv;

	if (!carrier)
		return -EINVAL;

	if (carrier > idata->spi->max_speed_hz / IR_SPI_BITS_PER_PULSE)
		return -EINVAL;

	idata->freq = carrier;

	return 0;
}

static int ir_spi_set_duty_cycle(struct rc_dev *dev, u32 duty_cycle)
{
	struct ir_spi_data *idata = dev->priv;
	int bits = (duty_cycle * 15) / 100;

	idata->pulse = GENMASK(bits, 0);

	if (idata->negated) {
		idata->pulse = ~idata->pulse;
		idata->space = 0xffff;
	} else {
		idata->space = 0;
	}

	return 0;
}

static int ir_spi_probe(struct spi_device *spi)
{
	struct device *dev = &spi->dev;
	int ret;
	u8 dc;
	struct ir_spi_data *idata;

	idata = devm_kzalloc(dev, sizeof(*idata), GFP_KERNEL);
	if (!idata)
		return -ENOMEM;

	idata->regulator = devm_regulator_get(dev, "irda_regulator");
	if (IS_ERR(idata->regulator))
		return PTR_ERR(idata->regulator);

	idata->rc = devm_rc_allocate_device(&spi->dev, RC_DRIVER_IR_RAW_TX);
	if (!idata->rc)
		return -ENOMEM;

	idata->rc->tx_ir           = ir_spi_tx;
	idata->rc->s_tx_carrier    = ir_spi_set_tx_carrier;
	idata->rc->s_tx_duty_cycle = ir_spi_set_duty_cycle;
	idata->rc->device_name	   = "IR SPI";
	idata->rc->driver_name     = IR_SPI_DRIVER_NAME;
	idata->rc->priv            = idata;
	idata->spi                 = spi;

	idata->negated = device_property_read_bool(dev, "led-active-low");
	ret = device_property_read_u8(dev, "duty-cycle", &dc);
	if (ret)
		dc = 50;

	/*
	 * ir_spi_set_duty_cycle() cannot fail, it returns int
	 * to be compatible with the rc->s_tx_duty_cycle function.
	 */
	ir_spi_set_duty_cycle(idata->rc, dc);

	idata->freq = IR_SPI_DEFAULT_FREQUENCY;

	ret = vx_mi_probe(idata);
	if (ret)
		dev_err(dev, "sweet MIUI: sin /dev/ir_spi: %d\n", ret);

	return devm_rc_register_device(dev, idata->rc);
}

static const struct of_device_id ir_spi_of_match[] = {
	{ .compatible = "ir-spi-led" },
	{}
};
MODULE_DEVICE_TABLE(of, ir_spi_of_match);

static const struct spi_device_id ir_spi_ids[] = {
	{ "ir-spi-led" },
	{}
};
MODULE_DEVICE_TABLE(spi, ir_spi_ids);

static struct spi_driver ir_spi_driver = {
	.probe = ir_spi_probe,
	.id_table = ir_spi_ids,
	.driver = {
		.name = IR_SPI_DRIVER_NAME,
		.of_match_table = ir_spi_of_match,
	},
};
module_spi_driver(ir_spi_driver);

MODULE_AUTHOR("Andi Shyti <andi@etezian.org>");
MODULE_DESCRIPTION("SPI IR LED");
MODULE_LICENSE("GPL v2");
