// SPDX-License-Identifier: GPL-2.0
/*
 * sweet: /dev/btpower mínimo para la HAL QTI de Bluetooth (bluetooth@1.0-qti).
 *
 * La HAL de RR/ColorOS enciende el WCN3990 con los ioctls del driver
 * bluetooth-power.c de msm-4.14 y luego habla HCI por /dev/ttyHS0. Aquí solo
 * se implementa lo que usa sweet: BT_CMD_PWR_CTRL (reguladores io, xtal, core
 * y pa en el orden de 4.14, con tensión y carga del DT) y BT_CMD_CHIPSET_VERS.
 * BT_CMD_SLIM_TEST (btfm slimbus) devuelve 0.
 *
 * Nodo DT (como bt_wcn3990 de sdmmagpie.dtsi):
 *   compatible = "qca,wcn3990";
 *   qca,bt-vdd-<n>-supply, qca,bt-vdd-<n>-voltage-level = <min max>,
 *   qca,bt-vdd-<n>-current-level = <uA>;  con n = io, xtal, core, pa.
 */
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>

#define BT_CMD_SLIM_TEST	0xbfac
#define BT_CMD_PWR_CTRL		0xbfad
#define BT_CMD_CHIPSET_VERS	0xbfae

static const char * const vx_bt_vreg_names[] = { "io", "xtal", "core", "pa" };
#define VX_BT_NVREG ARRAY_SIZE(vx_bt_vreg_names)

struct vx_bt_vreg {
	struct regulator *reg;
	u32 min_uv, max_uv, load_ua;
	bool on;
};

struct vx_btpower {
	struct device *dev;
	struct vx_bt_vreg vreg[VX_BT_NVREG];
	struct mutex lock;	/* estado de encendido */
	int pwr_state;
	int soc_id;
	struct miscdevice misc;
};

static struct vx_btpower *vx_bt;

static void vx_bt_power_off(struct vx_btpower *bt)
{
	int i;

	for (i = VX_BT_NVREG - 1; i >= 0; i--) {
		struct vx_bt_vreg *v = &bt->vreg[i];

		if (!v->on)
			continue;
		regulator_disable(v->reg);
		if (v->load_ua)
			regulator_set_load(v->reg, 0);
		v->on = false;
	}
}

static int vx_bt_power_on(struct vx_btpower *bt)
{
	int i, ret;

	for (i = 0; i < VX_BT_NVREG; i++) {
		struct vx_bt_vreg *v = &bt->vreg[i];

		if (v->on)
			continue;
		if (v->max_uv && regulator_count_voltages(v->reg) > 0) {
			ret = regulator_set_voltage(v->reg, v->min_uv, v->max_uv);
			if (ret)
				goto fail;
		}
		if (v->load_ua) {
			ret = regulator_set_load(v->reg, v->load_ua);
			if (ret < 0)
				goto fail;
		}
		ret = regulator_enable(v->reg);
		if (ret)
			goto fail;
		v->on = true;
	}
	return 0;
fail:
	dev_err(bt->dev, "vdd-%s: error %d al encender\n",
		vx_bt_vreg_names[i], ret);
	vx_bt_power_off(bt);
	return ret;
}

static long vx_bt_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	struct vx_btpower *bt = vx_bt;
	int ret = 0;

	switch (cmd) {
	case BT_CMD_SLIM_TEST:
		return 0;
	case BT_CMD_PWR_CTRL:
		mutex_lock(&bt->lock);
		dev_info(bt->dev, "BT_CMD_PWR_CTRL %lu (antes %d)\n", arg,
			 bt->pwr_state);
		if (bt->pwr_state != (int)arg) {
			if (arg)
				ret = vx_bt_power_on(bt);
			else
				vx_bt_power_off(bt);
			if (!ret)
				bt->pwr_state = (int)arg;
		}
		mutex_unlock(&bt->lock);
		return ret;
	case BT_CMD_CHIPSET_VERS:
		bt->soc_id = (int)arg;
		dev_info(bt->dev, "BT_CMD_CHIPSET_VERS 0x%x\n", bt->soc_id);
		return 0;
	default:
		return -ENOIOCTLCMD;
	}
}

static const struct file_operations vx_bt_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = vx_bt_ioctl,
	.compat_ioctl = vx_bt_ioctl,
};

static int vx_btpower_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct vx_btpower *bt;
	char prop[48];
	int i, ret;

	bt = devm_kzalloc(dev, sizeof(*bt), GFP_KERNEL);
	if (!bt)
		return -ENOMEM;
	bt->dev = dev;
	mutex_init(&bt->lock);

	for (i = 0; i < VX_BT_NVREG; i++) {
		struct vx_bt_vreg *v = &bt->vreg[i];
		u32 lv[2];

		snprintf(prop, sizeof(prop), "qca,bt-vdd-%s", vx_bt_vreg_names[i]);
		v->reg = devm_regulator_get(dev, prop);
		if (IS_ERR(v->reg))
			return dev_err_probe(dev, PTR_ERR(v->reg), "%s\n", prop);
		snprintf(prop, sizeof(prop), "qca,bt-vdd-%s-voltage-level",
			 vx_bt_vreg_names[i]);
		if (!of_property_read_u32_array(dev->of_node, prop, lv, 2)) {
			v->min_uv = lv[0];
			v->max_uv = lv[1];
		}
		snprintf(prop, sizeof(prop), "qca,bt-vdd-%s-current-level",
			 vx_bt_vreg_names[i]);
		of_property_read_u32(dev->of_node, prop, &v->load_ua);
	}

	bt->misc.minor = MISC_DYNAMIC_MINOR;
	bt->misc.name = "btpower";
	bt->misc.fops = &vx_bt_fops;
	vx_bt = bt;
	ret = misc_register(&bt->misc);
	if (ret) {
		vx_bt = NULL;
		return ret;
	}
	platform_set_drvdata(pdev, bt);
	dev_info(dev, "sweet btpower: /dev/btpower listo\n");
	return 0;
}

static void vx_btpower_remove(struct platform_device *pdev)
{
	struct vx_btpower *bt = platform_get_drvdata(pdev);

	misc_deregister(&bt->misc);
	mutex_lock(&bt->lock);
	vx_bt_power_off(bt);
	mutex_unlock(&bt->lock);
	vx_bt = NULL;
}

static const struct of_device_id vx_btpower_of[] = {
	{ .compatible = "qca,wcn3990" },
	{ }
};
MODULE_DEVICE_TABLE(of, vx_btpower_of);

static struct platform_driver vx_btpower_driver = {
	.probe = vx_btpower_probe,
	.remove = vx_btpower_remove,
	.driver = {
		.name = "vx-btpower",
		.of_match_table = vx_btpower_of,
	},
};
module_platform_driver(vx_btpower_driver);

MODULE_DESCRIPTION("sweet: /dev/btpower para la HAL QTI de Bluetooth (WCN3990)");
MODULE_LICENSE("GPL");
