// SPDX-License-Identifier: GPL-2.0
/*
 * sweet: mantiene encendido un SE QUPv3 que maneja TrustZone.
 *
 * En sweet (sm7150) el SPI del lector de huellas es el SE0 del wrapper QUP1
 * (0xa80000, pines 59-62 reservados a TZ). Las TA fpcswe/fsswe hablan con el
 * sensor por ese SPI, pero Linux no tiene ningún consumidor del SE y deja
 * apagados los relojes AHB/core del wrapper y su ruta de interconexión: el
 * sensor devuelve ID 0x0000. Este driver se asocia a un nodo
 * "vortex,qup-tz-keepalive" con la lista de relojes e interconexiones y los
 * mantiene activos mientras está cargado.
 *
 * Reposo: mientras el sistema duerme TZ no usa el SE
 * (el HAL está congelado), pero el reloj del SE (s0, hijo de bi_tcxo vía su
 * RCG) dejaba el XO votado en el conjunto de reposo y el SoC nunca llegaba a
 * aosd/cxsd. Ahora:
 *  - las rutas de interconexión llevan la etiqueta ACTIVE_ONLY: el RPMh las
 *    quita solo del conjunto de reposo (sin tocar nada al suspender);
 *  - al suspender se sueltan solo los relojes con padre (el del SE); los del
 *    wrapper (AHB, core, core_2x, sin padre, no cuelgan del XO) siguen
 *    encendidos. El intento anterior (8519b6ab0) lo soltaba todo y al
 *    reanudar encendía los relojes antes que el bus: core_2x quedaba
 *    «stuck at 'off'» y TZ tocaba el SE sin reloj → reinicio.
 * vx_qup_tz.soltar=0 vuelve a lo de antes (todo encendido siempre).
 */
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <dt-bindings/interconnect/qcom,icc.h>
#include <linux/interconnect.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

static unsigned int vx_bw_kbps = 76800;
module_param_named(bw_kbps, vx_bw_kbps, uint, 0444);

static bool vx_soltar = true;
module_param_named(soltar, vx_soltar, bool, 0444);

#define VX_QUP_TZ_MAX_CLK	8

struct vx_qup_tz {
	struct clk *se[VX_QUP_TZ_MAX_CLK];	/* relojes que se sueltan */
	int nse;
	bool suelto;
};

static void vx_icc_put(void *p)
{
	icc_put(p);
}

static int vx_qup_tz_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct clk_bulk_data *clks;
	struct vx_qup_tz *q;
	int nclk, nicc, i;

	q = devm_kzalloc(dev, sizeof(*q), GFP_KERNEL);
	if (!q)
		return -ENOMEM;
	platform_set_drvdata(pdev, q);

	nclk = devm_clk_bulk_get_all_enabled(dev, &clks);
	if (nclk < 0)
		return dev_err_probe(dev, nclk, "relojes\n");
	for (i = 0; vx_soltar && i < nclk && q->nse < VX_QUP_TZ_MAX_CLK; i++) {
		if (!clk_get_parent(clks[i].clk))
			continue;
		q->se[q->nse++] = clks[i].clk;
		dev_info(dev, "sweet qup-tz: %s se suelta al dormir\n",
			 __clk_get_name(clks[i].clk));
	}

	nicc = of_count_phandle_with_args(dev->of_node, "interconnects",
					  "#interconnect-cells");
	nicc = nicc > 0 ? nicc / 2 : 0;
	for (i = 0; i < nicc; i++) {
		struct icc_path *p = of_icc_get_by_index(dev, i);
		int ret;

		if (IS_ERR(p))
			return dev_err_probe(dev, PTR_ERR(p), "icc %d\n", i);
		ret = devm_add_action_or_reset(dev, vx_icc_put, p);
		if (ret)
			return ret;
		if (vx_soltar)
			icc_set_tag(p, QCOM_ICC_TAG_ACTIVE_ONLY);
		ret = icc_set_bw(p, vx_bw_kbps, vx_bw_kbps);
		if (ret)
			return dev_err_probe(dev, ret, "icc_set_bw %d\n", i);
	}

	dev_info(dev, "sweet qup-tz: %d relojes y %d rutas activas%s\n",
		 nclk, nicc, vx_soltar ? " (bus solo despierto)" : "");
	return 0;
}

static int vx_qup_tz_suspend(struct device *dev)
{
	struct vx_qup_tz *q = dev_get_drvdata(dev);
	int i;

	if (!q->nse)
		return 0;
	/* El reloj de devm sigue tomado: este es un segundo par
	 * disable/unprepare que deja la cuenta a 0 hasta reanudar. */
	for (i = q->nse - 1; i >= 0; i--)
		clk_disable_unprepare(q->se[i]);
	q->suelto = true;
	return 0;
}

static int vx_qup_tz_resume(struct device *dev)
{
	struct vx_qup_tz *q = dev_get_drvdata(dev);
	int i, n, ret = 0;

	if (!q->suelto)
		return 0;
	for (i = 0; i < q->nse; i++) {
		for (n = 0; n < 5; n++) {
			ret = clk_prepare_enable(q->se[i]);
			if (!ret)
				break;
			udelay(100);
		}
		if (ret)
			/* Sin este reloj la TA de la huella tocaría el SE
			 * apagado: mejor un aviso claro que un reinicio mudo. */
			dev_err(dev, "sweet qup-tz: %s al reanudar: %d\n",
				__clk_get_name(q->se[i]), ret);
	}
	q->suelto = false;
	return 0;
}

/* noirq: se suelta lo último al dormir y se recupera lo primero al
 * despertar, antes de que nadie pueda llegar a la TA. */
static const struct dev_pm_ops vx_qup_tz_pm = {
	NOIRQ_SYSTEM_SLEEP_PM_OPS(vx_qup_tz_suspend, vx_qup_tz_resume)
};

static const struct of_device_id vx_qup_tz_of[] = {
	{ .compatible = "vortex,qup-tz-keepalive" },
	{ }
};
MODULE_DEVICE_TABLE(of, vx_qup_tz_of);

static struct platform_driver vx_qup_tz_driver = {
	.probe = vx_qup_tz_probe,
	.driver = {
		.name = "vx-qup-tz",
		.of_match_table = vx_qup_tz_of,
		.pm = pm_sleep_ptr(&vx_qup_tz_pm),
	},
};
module_platform_driver(vx_qup_tz_driver);

MODULE_DESCRIPTION("sweet: mantiene activo un SE QUPv3 de TrustZone");
MODULE_LICENSE("GPL");
