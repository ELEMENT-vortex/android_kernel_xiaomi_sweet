// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: mínimos de tensión con frío (zonas *-lowf del 4.14).
 *
 * Por debajo de 5 °C los transistores necesitan más tensión para la misma
 * frecuencia. El 4.14, en cuanto uno de los 13 sensores baja de ahí y hasta que
 * todos pasan de 10 °C, pone mínimos a CX (por el AOP), MX, los dos grupos de
 * CPU (bit del hardware de límites), la GPU (430 MHz) y pide al módem y al ADSP
 * que hagan lo mismo.
 *
 * Allí lo dispara una interrupción que despierta al teléfono. Las zonas térmicas
 * de Linux no tienen límites por abajo, así que aquí se mira cada 10 s (30 s si
 * hace calor) con un trabajo que no despierta a nadie, y antes de dormir se ponen
 * ya los mínimos si algún sensor baja de 15 °C.
 */
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_qos.h>
#include <linux/pm_runtime.h>
#include <linux/soc/qcom/qcom_aoss.h>
#include <linux/suspend.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

#include "vx_tmd.h"

/*
 * qcom_aoss va como módulo en el ramdisk (lo carga init antes que nada) y este
 * driver dentro del kernel: sus funciones se buscan al arrancar.
 */
static typeof(&qmp_send) vx_qmp_send;

#define VX_T_ENTRA		5000
#define VX_T_SALE		10000
#define VX_T_TEMPLADO		25000

static const char * const vx_zonas[] = {
	"aoss0-thermal", "cpu0-thermal", "cpu6-thermal", "gpuss0-thermal",
	"cwlan-thermal", "audio-thermal", "ddr-thermal", "q6-hvx-thermal",
	"camera-thermal", "mdm-core-thermal", "mdm-dsp-thermal", "npu-thermal",
	"video-thermal",
};

struct vx_frio {
	struct device *dev;
	struct qmp *qmp;
	void __iomem *cpu_min[2];
	struct device *gpu;
	struct dev_pm_qos_request gpu_req;
	u32 gpu_khz;
	u32 mx_nivel;
	struct delayed_work work;
	struct notifier_block nb_pm;
	struct mutex lock;
	bool frio;
	bool gpu_puesto;
};

/* Pruebas: temperatura mínima forzada, en miligrados (INT_MIN = la de verdad) */
static int t_forzada = INT_MIN;
module_param(t_forzada, int, 0644);
static int estado;
module_param(estado, int, 0444);
MODULE_PARM_DESC(estado, "1 = mínimos de frío puestos");

static int vx_frio_minima(void)
{
	int i, t, min = INT_MAX;

	if (t_forzada != INT_MIN)
		return t_forzada;
	for (i = 0; i < ARRAY_SIZE(vx_zonas); i++) {
		struct thermal_zone_device *tz = thermal_zone_get_zone_by_name(vx_zonas[i]);

		if (!IS_ERR(tz) && !thermal_zone_get_temp(tz, &t) && t < min)
			min = t;
	}
	return min;
}

static void vx_frio_poner(struct vx_frio *f, bool frio, int t)
{
	int rc_cx, rc_mx = 0, rc_gpu = 0, i;

	/* al entrar, primero las tensiones y luego lo que depende de ellas */
	rc_cx = vx_qmp_send(f->qmp, "{class: volt_flr, event:zero_temp, res:%s, value:%s}",
			 "cx", frio ? "on" : "off");
	if (frio) {
		rc_mx = pm_runtime_resume_and_get(f->dev);
		if (!rc_mx)
			rc_mx = dev_pm_genpd_set_performance_state(f->dev, f->mx_nivel);
	} else if (f->frio) {
		dev_pm_genpd_set_performance_state(f->dev, 0);
		pm_runtime_put_sync(f->dev);
	}
	for (i = 0; i < ARRAY_SIZE(f->cpu_min); i++)
		writel(frio, f->cpu_min[i]);
	if (f->gpu && frio && !f->gpu_puesto) {
		rc_gpu = dev_pm_qos_add_request(f->gpu, &f->gpu_req,
						DEV_PM_QOS_MIN_FREQUENCY, f->gpu_khz);
		f->gpu_puesto = rc_gpu >= 0;
	} else if (!frio && f->gpu_puesto) {
		dev_pm_qos_remove_request(&f->gpu_req);
		f->gpu_puesto = false;
	}
	vx_tmd_frio(frio);
	f->frio = frio;
	estado = frio;
	dev_info(f->dev, "sweet frío: mínima %d.%d °C, mínimos de tensión %s (cx %d, mx %d, gpu %d, cpu %u/%u)\n",
		 t / 1000, abs(t % 1000) / 100, frio ? "puestos" : "quitados", rc_cx, rc_mx,
		 min(rc_gpu, 0), readl(f->cpu_min[0]), readl(f->cpu_min[1]));
}

static int vx_frio_mirar(struct vx_frio *f, int entra)
{
	int t;

	mutex_lock(&f->lock);
	t = vx_frio_minima();
	if (t != INT_MAX) {
		if (!f->frio && t <= entra)
			vx_frio_poner(f, true, t);
		else if (f->frio && t > max(entra, VX_T_SALE))
			vx_frio_poner(f, false, t);
	}
	mutex_unlock(&f->lock);
	return t;
}

static void vx_frio_work(struct work_struct *w)
{
	struct vx_frio *f = container_of(to_delayed_work(w), struct vx_frio, work);
	int t = vx_frio_mirar(f, VX_T_ENTRA);

	queue_delayed_work(system_power_efficient_wq, &f->work,
			   (t > VX_T_TEMPLADO ? 30 : 10) * HZ);
}

static int vx_frio_pm(struct notifier_block *nb, unsigned long ev, void *p)
{
	struct vx_frio *f = container_of(nb, struct vx_frio, nb_pm);

	switch (ev) {
	case PM_SUSPEND_PREPARE:
		/*
		 * sweet (revisión 20/12): mismo umbral que despierto (5 °C, como
		 * el 4.14). Con 15 °C, en una habitación fresca ponía MX a NOM en
		 * el voto de reposo (sin retención de MX ni sueño profundo del
		 * AOSS) y CPU/GPU con mínimos altos, y oscilaba en cada suspensión.
		 */
		cancel_delayed_work_sync(&f->work);
		vx_frio_mirar(f, VX_T_ENTRA);
		break;
	case PM_POST_SUSPEND:
		mod_delayed_work(system_power_efficient_wq, &f->work, 0);
		break;
	}
	return NOTIFY_OK;
}

static int vx_frio_aop(struct vx_frio *f)
{
	typeof(&qmp_get) coger = symbol_get(qmp_get);

	if (!coger)
		return -EPROBE_DEFER;
	f->qmp = coger(f->dev);
	if (!IS_ERR(f->qmp))
		vx_qmp_send = symbol_get(qmp_send);
	symbol_put(qmp_get);
	if (IS_ERR(f->qmp))
		return PTR_ERR(f->qmp);
	return vx_qmp_send ? 0 : -EPROBE_DEFER;
}

static int vx_frio_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np;
	u32 reg[2];
	struct vx_frio *f;
	int rc, i;

	f = devm_kzalloc(dev, sizeof(*f), GFP_KERNEL);
	if (!f)
		return -ENOMEM;
	f->dev = dev;
	mutex_init(&f->lock);
	/* LIMITS_CLUSTER_MIN_FREQ de cada grupo; la página es de lmh.c */
	rc = of_property_read_u32_array(dev->of_node, "vortex,cpu-min", reg, ARRAY_SIZE(reg));
	if (rc)
		return rc;
	for (i = 0; i < ARRAY_SIZE(reg); i++) {
		f->cpu_min[i] = devm_ioremap(dev, reg[i], 4);
		if (!f->cpu_min[i])
			return -ENOMEM;
	}
	if (of_property_read_u32(dev->of_node, "vortex,mx-nivel", &f->mx_nivel))
		f->mx_nivel = 256;
	if (of_property_read_u32(dev->of_node, "vortex,gpu-min-khz", &f->gpu_khz))
		f->gpu_khz = 430000;
	np = of_parse_phandle(dev->of_node, "vortex,gpu", 0);
	if (np) {
		struct platform_device *g = of_find_device_by_node(np);

		of_node_put(np);
		f->gpu = g ? &g->dev : NULL;
	}

	/* lo último que puede faltar; el driver no se desmonta */
	rc = vx_frio_aop(f);
	if (rc)
		return dev_err_probe(dev, rc, "sin AOP\n");

	platform_set_drvdata(pdev, f);
	pm_runtime_enable(dev);
	INIT_DEFERRABLE_WORK(&f->work, vx_frio_work);
	f->nb_pm.notifier_call = vx_frio_pm;
	rc = register_pm_notifier(&f->nb_pm);
	if (rc)
		return rc;
	queue_delayed_work(system_power_efficient_wq, &f->work, 5 * HZ);
	return 0;
}

static const struct of_device_id vx_frio_dt[] = {
	{ .compatible = "vortex,frio" },
	{}
};

static struct platform_driver vx_frio_driver = {
	.probe = vx_frio_probe,
	.driver = {
		.name = "vx_frio",
		.of_match_table = vx_frio_dt,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(vx_frio_driver);
