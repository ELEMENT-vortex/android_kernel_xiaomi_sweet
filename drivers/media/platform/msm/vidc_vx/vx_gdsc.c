// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet vidc_vx: GDSC de vídeo (mvsc, mvs0, mvs1) como reguladores.
 *
 * msm_vidc de msm-4.14 trata los GDSC (iris-ctl, vcodec, cvp) como
 * reguladores (*-supply). En 6.18
 * el videocc los expone como dominios de energía (genpd). Cada nodo
 * "vortex,vidc-gdsc" tiene un power-domains y registra un regulador cuyo
 * enable/disable hace pm_runtime get/put sobre el dominio.
 *
 * El modo REGULATOR_MODE_FAST (control por hardware de mvs0/mvs1, nodos
 * con qcom,support-hw-trigger) pasa el genpd a modo HW.
 */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>

struct vx_gdsc {
	struct device *dev;
	struct regulator_desc desc;
	bool on;
	bool hw;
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
	/*
	 * Si se apagó con el núcleo colgado, genpd sigue creyendo que manda el
	 * hardware y no volvería a escribir el bit. Recién encendido contesta.
	 */
	if (g->hw && !dev_pm_genpd_set_hwmode(g->dev, false))
		g->hw = false;
	g->on = true;
	return 0;
}

static int vx_gdsc_disable(struct regulator_dev *rdev)
{
	struct vx_gdsc *g = rdev_get_drvdata(rdev);

	/* nunca se apaga en modo hardware: primero vuelve a software */
	if (g->hw && !dev_pm_genpd_set_hwmode(g->dev, false))
		g->hw = false;
	g->mode = REGULATOR_MODE_NORMAL;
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
	bool hw = mode == REGULATOR_MODE_FAST;
	int rc;

	/*
	 * msm_vidc pasa a REGULATOR_MODE_FAST (control por hardware) los GDSC
	 * con qcom,support-hw-trigger (mvs0/mvs1) tras arrancar el firmware:
	 * desde ahí el firmware enciende y apaga el núcleo de codificación. Si
	 * se queda en control software, el firmware se cuelga en la primera
	 * sesión (watchdog). En 6.18 es el modo HW del genpd (HW_CTRL_TRIGGER).
	 */
	if (g->on && g->hw != hw) {
		rc = dev_pm_genpd_set_hwmode(g->dev, hw);
		if (rc && hw) {
			dev_err(g->dev, "modo hardware del GDSC: %d\n", rc);
			return rc;
		}
		/*
		 * Volver a software no falla nunca en msm-4.14. Aquí el genpd
		 * espera a que el núcleo se encienda y, si está colgado,
		 * devuelve -ETIMEDOUT; con ese error msm_vidc no llamaba a
		 * regulator_disable() y el núcleo quedaba encendido hasta
		 * reiniciar. El bit ya está quitado: se avisa y se apaga.
		 */
		if (rc)
			dev_warn(g->dev, "el núcleo no contesta (%d), se apaga igual\n",
				 rc);
		else
			g->hw = hw;
	}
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
	{ .compatible = "vortex,vidc-gdsc" },
	{ }
};

static struct platform_driver vx_gdsc_driver = {
	.probe = vx_gdsc_probe,
	.driver = {
		.name = "vx-vidc-gdsc",
		.of_match_table = vx_gdsc_match,
	},
};

static int __init vx_gdsc_init(void)
{
	return platform_driver_register(&vx_gdsc_driver);
}
module_init(vx_gdsc_init);

static void vx_gdsc_exit(void)
{
	platform_driver_unregister(&vx_gdsc_driver);
}
module_exit(vx_gdsc_exit);
