// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2022, The Linux Foundation. All rights reserved.

#include <linux/export.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/soc/qcom/vx_lpass.h>

#include "lpass-macro-common.h"

static DEFINE_MUTEX(lpass_codec_mutex);
static enum lpass_codec_version lpass_codec_version;

/*
 * sweet (sweet): enlace gestionado con el dispositivo q6afe-clocks que da
 * los relojes. fw_devlink enlaza con el remoteproc (ancestro), que no se
 * desenlaza cuando el ADSP se reinicia: sin este enlace, el consumidor se
 * queda con relojes huérfanos (clk_nodrv_ops, -ENXIO). Con él, al caer el
 * ADSP el consumidor se desenlaza antes de que se borren los relojes y luego
 * se puede volver a sondar.
 */
static void vx_link_q6afe_clocks(struct device *dev)
{
	struct of_phandle_iterator it;
	int err;

	of_for_each_phandle(&it, err, dev->of_node, "clocks", "#clock-cells", 0) {
		struct platform_device *sup;

		if (!of_device_is_compatible(it.node, "qcom,q6afe-clocks"))
			continue;
		sup = of_find_device_by_node(it.node);
		of_node_put(it.node);
		if (sup) {
			if (!device_link_add(dev, &sup->dev, DL_FLAG_AUTOREMOVE_CONSUMER))
				dev_warn(dev, "sweet: sin enlace con %s\n", dev_name(&sup->dev));
			put_device(&sup->dev);
		}
		break;
	}
}

/*
 * sweet: registros de los macros. Con el ADSP caído no se tocan (el «dev_up»
 * de bolero en el 4.14): colgarían el núcleo, y al retirar los macros tras una
 * caída aún se escriben, también desde regcache_sync(), que no mira cache_only.
 */
static int vx_macro_reg_read(void *base, unsigned int reg, unsigned int *val)
{
	*val = vx_lpass_vivo() ? readl((void __iomem *)base + reg) : 0;
	return 0;
}

static int vx_macro_reg_write(void *base, unsigned int reg, unsigned int val)
{
	if (vx_lpass_vivo())
		writel(val, (void __iomem *)base + reg);
	return 0;
}

struct regmap *vx_lpass_macro_regmap(struct device *dev, void __iomem *base,
				     const struct regmap_config *config)
{
	struct regmap_config cfg = *config;

	cfg.reg_read = vx_macro_reg_read;
	cfg.reg_write = vx_macro_reg_write;
	cfg.fast_io = true;	/* se usa con el cerrojo de los relojes tomado */

	return devm_regmap_init(dev, NULL, (void __force *)base, &cfg);
}
EXPORT_SYMBOL_GPL(vx_lpass_macro_regmap);

struct lpass_macro *lpass_macro_pds_init(struct device *dev)
{
	struct lpass_macro *l_pds;
	int ret;

	vx_link_q6afe_clocks(dev);

	if (!of_property_present(dev->of_node, "power-domains"))
		return NULL;

	l_pds = devm_kzalloc(dev, sizeof(*l_pds), GFP_KERNEL);
	if (!l_pds)
		return ERR_PTR(-ENOMEM);

	l_pds->macro_pd = dev_pm_domain_attach_by_name(dev, "macro");
	if (IS_ERR_OR_NULL(l_pds->macro_pd)) {
		ret = l_pds->macro_pd ? PTR_ERR(l_pds->macro_pd) : -ENODATA;
		goto macro_err;
	}

	ret = pm_runtime_resume_and_get(l_pds->macro_pd);
	if (ret < 0)
		goto macro_sync_err;

	l_pds->dcodec_pd = dev_pm_domain_attach_by_name(dev, "dcodec");
	if (IS_ERR_OR_NULL(l_pds->dcodec_pd)) {
		ret = l_pds->dcodec_pd ? PTR_ERR(l_pds->dcodec_pd) : -ENODATA;
		goto dcodec_err;
	}

	ret = pm_runtime_resume_and_get(l_pds->dcodec_pd);
	if (ret < 0)
		goto dcodec_sync_err;
	return l_pds;

dcodec_sync_err:
	dev_pm_domain_detach(l_pds->dcodec_pd, false);
dcodec_err:
	pm_runtime_put(l_pds->macro_pd);
macro_sync_err:
	dev_pm_domain_detach(l_pds->macro_pd, false);
macro_err:
	return ERR_PTR(ret);
}
EXPORT_SYMBOL_GPL(lpass_macro_pds_init);

void lpass_macro_pds_exit(struct lpass_macro *pds)
{
	if (pds) {
		pm_runtime_put(pds->macro_pd);
		dev_pm_domain_detach(pds->macro_pd, false);
		pm_runtime_put(pds->dcodec_pd);
		dev_pm_domain_detach(pds->dcodec_pd, false);
	}
}
EXPORT_SYMBOL_GPL(lpass_macro_pds_exit);

void lpass_macro_set_codec_version(enum lpass_codec_version version)
{
	mutex_lock(&lpass_codec_mutex);
	lpass_codec_version = version;
	mutex_unlock(&lpass_codec_mutex);
}
EXPORT_SYMBOL_GPL(lpass_macro_set_codec_version);

enum lpass_codec_version lpass_macro_get_codec_version(void)
{
	enum lpass_codec_version ver;

	mutex_lock(&lpass_codec_mutex);
	ver = lpass_codec_version;
	mutex_unlock(&lpass_codec_mutex);

	return ver;
}
EXPORT_SYMBOL_GPL(lpass_macro_get_codec_version);

MODULE_DESCRIPTION("Common macro driver");
MODULE_LICENSE("GPL");
