// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet camera_vx: GDSC de cámara como reguladores.
 *
 * El driver Spectra de msm-4.14 trata los GDSC (titan_top, ife_0/1, ipe_0/1,
 * bps) como reguladores ("camss-vdd-supply", "gdscr-supply", ...). En 6.18
 * el camcc los expone como dominios de energía (genpd). Cada nodo
 * "vortex,cam-gdsc" tiene un power-domains y registra un regulador cuyo
 * enable/disable hace pm_runtime get/put sobre el dominio.
 *
 * El modo (control por hardware de IPE/BPS) se acepta y se ignora: el
 * GDSC queda bajo control software mientras está activo.
 */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>

struct vx_gdsc {
	struct device *dev;
	struct regulator_desc desc;
	bool on;
	unsigned int mode;
};

static int vx_gdsc_enable(struct regulator_dev *rdev)
{
	struct vx_gdsc *g = rdev_get_drvdata(rdev);
	int rc = pm_runtime_resume_and_get(g->dev);

	if (rc < 0) {
		dev_err(g->dev, "no se pudo encender el GDSC: %d\n", rc);
		return rc;
	}
	g->on = true;
	return 0;
}

static int vx_gdsc_disable(struct regulator_dev *rdev)
{
	struct vx_gdsc *g = rdev_get_drvdata(rdev);

	g->on = false;
	pm_runtime_put_sync(g->dev);
	return 0;
}

static int vx_gdsc_is_enabled(struct regulator_dev *rdev)
{
	struct vx_gdsc *g = rdev_get_drvdata(rdev);

	return g->on;
}

static int vx_gdsc_set_mode(struct regulator_dev *rdev, unsigned int mode)
{
	struct vx_gdsc *g = rdev_get_drvdata(rdev);

	g->mode = mode;
	return 0;
}

static unsigned int vx_gdsc_get_mode(struct regulator_dev *rdev)
{
	struct vx_gdsc *g = rdev_get_drvdata(rdev);

	return g->mode;
}

static const struct regulator_ops vx_gdsc_ops = {
	.enable = vx_gdsc_enable,
	.disable = vx_gdsc_disable,
	.is_enabled = vx_gdsc_is_enabled,
	.set_mode = vx_gdsc_set_mode,
	.get_mode = vx_gdsc_get_mode,
};

static int vx_gdsc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct regulator_config cfg = { };
	struct regulator_init_data *init;
	struct regulator_dev *rdev;
	struct vx_gdsc *g;
	int rc;

	g = devm_kzalloc(dev, sizeof(*g), GFP_KERNEL);
	if (!g)
		return -ENOMEM;
	g->dev = dev;
	g->mode = REGULATOR_MODE_NORMAL;
	g->desc.name = dev_name(dev);
	g->desc.type = REGULATOR_VOLTAGE;
	g->desc.owner = THIS_MODULE;
	g->desc.ops = &vx_gdsc_ops;

	init = of_get_regulator_init_data(dev, dev->of_node, &g->desc);
	if (!init)
		return -ENOMEM;
	init->constraints.valid_ops_mask |= REGULATOR_CHANGE_STATUS |
					    REGULATOR_CHANGE_MODE;
	init->constraints.valid_modes_mask |= REGULATOR_MODE_NORMAL |
					      REGULATOR_MODE_FAST;
	if (init->constraints.name)
		g->desc.name = init->constraints.name;

	rc = devm_pm_runtime_enable(dev);
	if (rc)
		return rc;

	cfg.dev = dev;
	cfg.init_data = init;
	cfg.driver_data = g;
	cfg.of_node = dev->of_node;
	rdev = devm_regulator_register(dev, &g->desc, &cfg);
	if (IS_ERR(rdev))
		return dev_err_probe(dev, PTR_ERR(rdev), "registro del regulador\n");
	dev_info(dev, "GDSC %s como regulador\n", g->desc.name);
	return 0;
}

static const struct of_device_id vx_gdsc_match[] = {
	{ .compatible = "vortex,cam-gdsc" },
	{ }
};

static struct platform_driver vx_gdsc_driver = {
	.probe = vx_gdsc_probe,
	.driver = {
		.name = "vx-cam-gdsc",
		.of_match_table = vx_gdsc_match,
	},
};

static int __init vx_gdsc_init(void)
{
	return platform_driver_register(&vx_gdsc_driver);
}
module_init(vx_gdsc_init);
