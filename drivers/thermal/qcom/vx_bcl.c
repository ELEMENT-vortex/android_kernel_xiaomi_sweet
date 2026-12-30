// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: límite por batería del sweet (bcl_pmic5 + bcl_soc del 4.14).
 *
 * El PM6150 compara por su cuenta la tensión y la corriente de la batería y
 * avisa por tres interrupciones (niveles 0 a 2). El 4.14 responde quitando del
 * reparto los dos núcleos grandes mientras dura, y también cuando queda un 10 %
 * de batería o menos. Aquí no se pueden aislar núcleos: se bajan a su frecuencia
 * mínima, y el planificador, que ve el tope, reparte en los pequeños.
 *
 * Las medidas salen además como zonas térmicas con los nombres del 4.14 (mA, mV
 * y %), que es como las leen los servicios del fabricante.
 */
#include <linux/cpufreq.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm.h>
#include <linux/pm_qos.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>

#define BCL_STATUS		0x08
#define BCL_MONITOR_EN		0x46
#define BCL_VBAT_ADC_LOW	0x48	/* y COMP_LOW, COMP_TLOW */
#define BCL_IBAT_HIGH		0x4b	/* mA; en pasos de 39 */
#define BCL_IBAT_TOO_HIGH	0x4c
#define BCL_VBAT_READ		0x76
#define BCL_IBAT_READ		0x86
#define BCL_NIVELES		GENMASK(2, 0)

#define BCL_IBAT_UA		78127
#define BCL_VBAT_UV		49827
#define BCL_VBAT_SIN_LECTURA	127

#define VX_PASO_MS		100	/* polling-delay-passive del 4.14 */

/* ids de las zonas térmicas, como en el 4.14 */
enum { Z_IBAT0, Z_IBAT1, Z_VBAT0, Z_VBAT1, Z_VBAT2, Z_LVL0, Z_LVL1, Z_LVL2, Z_N };

struct vx_bcl;

struct vx_bcl_zona {
	struct vx_bcl *b;
	int id;
	int ultimo;
};

struct vx_bcl {
	struct device *dev;
	struct regmap *rm;
	u32 base;
	bool limita;
	bool en_nivel;
	unsigned int veces[3];
	struct delayed_work work;
	struct vx_bcl_zona zona[Z_N];
};

/* ---- tope de los núcleos grandes, común a batería baja y a los avisos ---- */
#define VX_CPU_GRANDE		6

enum { Q_NIVEL = BIT(0), Q_SOC = BIT(1) };

static DEFINE_MUTEX(vx_tope_lock);
static struct cpufreq_policy *vx_pol;
static struct freq_qos_request vx_req;
static unsigned long vx_quien;

static int vx_tope_init(void)
{
	int rc = 0;

	mutex_lock(&vx_tope_lock);
	if (!vx_pol) {
		struct cpufreq_policy *pol = cpufreq_cpu_get(VX_CPU_GRANDE);

		if (!pol) {
			rc = -EPROBE_DEFER;
		} else {
			rc = freq_qos_add_request(&pol->constraints, &vx_req, FREQ_QOS_MAX,
						  FREQ_QOS_MAX_DEFAULT_VALUE);
			if (rc < 0) {
				cpufreq_cpu_put(pol);
			} else {
				vx_pol = pol;	/* no se suelta: driver integrado */
				rc = 0;
			}
		}
	}
	mutex_unlock(&vx_tope_lock);
	return rc;
}

static void vx_tope(unsigned long quien, bool on)
{
	unsigned long antes;

	mutex_lock(&vx_tope_lock);
	antes = vx_quien;
	if (on)
		vx_quien |= quien;
	else
		vx_quien &= ~quien;
	if (!antes != !vx_quien)
		freq_qos_update_request(&vx_req, vx_quien ? vx_pol->cpuinfo.min_freq :
					FREQ_QOS_MAX_DEFAULT_VALUE);
	mutex_unlock(&vx_tope_lock);
}

/* ---- medidas del PMIC ---- */
static int vx_bcl_leer(struct vx_bcl *b, u32 reg, unsigned int *v)
{
	return regmap_read(b->rm, b->base + reg, v);
}

static int vx_bcl_temp(struct thermal_zone_device *tz, int *val)
{
	struct vx_bcl_zona *z = thermal_zone_device_priv(tz);
	unsigned int v;
	int rc;

	switch (z->id) {
	case Z_IBAT0:
	case Z_IBAT1:
		rc = vx_bcl_leer(z->b, BCL_IBAT_READ, &v);
		/* a veces lee 0 si se le pregunta seguido: vale la anterior */
		if (!rc && v)
			z->ultimo = sign_extend32(v, 7) * BCL_IBAT_UA / 1000;
		break;
	case Z_VBAT0:
	case Z_VBAT1:
	case Z_VBAT2:
		rc = vx_bcl_leer(z->b, BCL_VBAT_READ, &v);
		if (!rc && v != BCL_VBAT_SIN_LECTURA)
			z->ultimo = v * BCL_VBAT_UV / 1000;
		break;
	default:
		rc = vx_bcl_leer(z->b, BCL_STATUS, &v);
		if (!rc)
			z->ultimo = v & BIT(z->id - Z_LVL0);
	}
	*val = z->ultimo;
	return rc;
}

static const struct thermal_zone_device_ops vx_bcl_ops = { .get_temp = vx_bcl_temp };

static void vx_bcl_medir(struct vx_bcl *b, const char *que)
{
	unsigned int ib = 0, vb = 0;

	vx_bcl_leer(b, BCL_IBAT_READ, &ib);
	vx_bcl_leer(b, BCL_VBAT_READ, &vb);
	dev_info_ratelimited(b->dev, "sweet BCL: %s, ibat %d mA, vbat %d mV (avisos %u/%u/%u)\n",
			     que, sign_extend32(ib, 7) * BCL_IBAT_UA / 1000,
			     vb * BCL_VBAT_UV / 1000, b->veces[0], b->veces[1], b->veces[2]);
}

/* Se repite cada 100 ms hasta que el PMIC baja el aviso. */
static void vx_bcl_work(struct work_struct *w)
{
	struct vx_bcl *b = container_of(to_delayed_work(w), struct vx_bcl, work);
	unsigned int st;
	bool on;

	if (vx_bcl_leer(b, BCL_STATUS, &st))
		st = 0;
	on = st & BCL_NIVELES;
	vx_tope(Q_NIVEL, on);
	if (on != b->en_nivel)
		vx_bcl_medir(b, on ? "núcleos grandes al mínimo" : "fin del límite");
	b->en_nivel = on;
	if (on)
		mod_delayed_work(system_highpri_wq, &b->work, msecs_to_jiffies(VX_PASO_MS));
}

static irqreturn_t vx_bcl_irq(int irq, void *dato)
{
	struct vx_bcl_zona *z = dato;
	struct vx_bcl *b = z->b;
	unsigned int st;

	if (!vx_bcl_leer(b, BCL_STATUS, &st) && (st & BIT(z->id - Z_LVL0))) {
		b->veces[z->id - Z_LVL0]++;
		mod_delayed_work(system_highpri_wq, &b->work, 0);
	}
	return IRQ_HANDLED;
}

static int vx_bcl_resume(struct device *dev)
{
	struct vx_bcl *b = dev_get_drvdata(dev);

	/* el aviso es por flanco: uno durante el sueño no se repite */
	if (b->limita)
		mod_delayed_work(system_highpri_wq, &b->work, 0);
	return 0;
}
static DEFINE_SIMPLE_DEV_PM_OPS(vx_bcl_pm, NULL, vx_bcl_resume);

static void vx_bcl_fuera(void *dato)
{
	struct vx_bcl *b = dato;

	cancel_delayed_work_sync(&b->work);
	if (b->limita)
		vx_tope(Q_NIVEL, false);
}

static int vx_bcl_probe(struct platform_device *pdev)
{
	static const char * const irqs[] = { "bcl-lvl0", "bcl-lvl1", "bcl-lvl2" };
	struct device *dev = &pdev->dev;
	unsigned int v[6] = {}, i;
	struct vx_bcl *b;
	int rc, irq;

	b = devm_kzalloc(dev, sizeof(*b), GFP_KERNEL);
	if (!b)
		return -ENOMEM;
	b->dev = dev;
	b->rm = dev_get_regmap(dev->parent, NULL);
	if (!b->rm)
		return -ENODEV;
	rc = of_property_read_u32(dev->of_node, "reg", &b->base);
	if (rc)
		return rc;
	b->limita = of_property_read_bool(dev->of_node, "vortex,limita-cpu");
	if (b->limita) {
		rc = vx_tope_init();
		if (rc)
			return dev_err_probe(dev, rc, "sin cpufreq\n");
	}
	INIT_DELAYED_WORK(&b->work, vx_bcl_work);
	rc = devm_add_action_or_reset(dev, vx_bcl_fuera, b);
	if (rc)
		return rc;
	platform_set_drvdata(pdev, b);

	/* umbrales de corriente: en el 4.14 los pone la zona térmica */
	if (!of_property_read_u32(dev->of_node, "vortex,ibat-alta-ma", &v[0]))
		regmap_write(b->rm, b->base + BCL_IBAT_HIGH, v[0] * 2000 / BCL_IBAT_UA);
	if (!of_property_read_u32(dev->of_node, "vortex,ibat-muy-alta-ma", &v[0]))
		regmap_write(b->rm, b->base + BCL_IBAT_TOO_HIGH, v[0] * 2000 / BCL_IBAT_UA);

	for (i = 0; i < Z_N; i++) {
		struct thermal_zone_device *tz;

		b->zona[i].b = b;
		b->zona[i].id = i;
		tz = devm_thermal_of_zone_register(dev, i, &b->zona[i], &vx_bcl_ops);
		if (IS_ERR(tz) && PTR_ERR(tz) != -ENODEV)
			return dev_err_probe(dev, PTR_ERR(tz), "zona %u\n", i);
	}

	for (i = 0; b->limita && i < ARRAY_SIZE(irqs); i++) {
		irq = platform_get_irq_byname(pdev, irqs[i]);
		if (irq < 0)
			return irq;
		rc = devm_request_threaded_irq(dev, irq, NULL, vx_bcl_irq, IRQF_ONESHOT,
					       irqs[i], &b->zona[Z_LVL0 + i]);
		if (rc)
			return dev_err_probe(dev, rc, "IRQ %s\n", irqs[i]);
	}
	for (i = 0; i < 5; i++)
		vx_bcl_leer(b, BCL_VBAT_ADC_LOW + i, &v[i]);
	vx_bcl_leer(b, BCL_MONITOR_EN, &v[5]);
	regmap_write(b->rm, b->base + BCL_MONITOR_EN, BIT(7));
	dev_info(dev, "sweet BCL: umbrales vbat %u/%u/%u mV, ibat %u/%u mA, vigilancia %02x->80\n",
		 v[0] * BCL_VBAT_UV / 2000, 2250 + v[1] * 25, 2250 + v[2] * 25,
		 v[3] * BCL_IBAT_UA / 2000, v[4] * BCL_IBAT_UA / 2000, v[5]);
	if (b->limita)
		mod_delayed_work(system_highpri_wq, &b->work, 0);
	return 0;
}

static const struct of_device_id vx_bcl_dt[] = {
	{ .compatible = "vortex,bcl-pmic5" },
	{}
};

static struct platform_driver vx_bcl_driver = {
	.probe = vx_bcl_probe,
	.driver = {
		.name = "vx_bcl",
		.of_match_table = vx_bcl_dt,
		.pm = pm_sleep_ptr(&vx_bcl_pm),
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(vx_bcl_driver);

/* ---- porcentaje de batería (bcl_soc) ---- */
struct vx_soc {
	struct device *dev;
	struct notifier_block nb;
	struct work_struct work;
	u32 minimo;
	bool baja;
};

/* Pruebas: porcentaje forzado (-1 = el de verdad) */
static int soc_forzado = -1;
static struct vx_soc *vx_soc_g;

static int vx_soc_forzar(const char *val, const struct kernel_param *kp)
{
	int rc = param_set_int(val, kp);

	if (!rc && vx_soc_g)
		schedule_work(&vx_soc_g->work);
	return rc;
}

static const struct kernel_param_ops vx_soc_forzar_ops = {
	.set = vx_soc_forzar,
	.get = param_get_int,
};
module_param_cb(soc_forzado, &vx_soc_forzar_ops, &soc_forzado, 0644);

static int vx_soc_leer(int *val)
{
	struct power_supply *bat;
	union power_supply_propval v;
	int rc;

	*val = 100;
	if (soc_forzado >= 0) {
		*val = soc_forzado;
		return 0;
	}
	bat = power_supply_get_by_name("battery");
	if (!bat)
		return 0;
	rc = power_supply_get_property(bat, POWER_SUPPLY_PROP_CAPACITY, &v);
	power_supply_put(bat);
	if (!rc)
		*val = v.intval;
	return rc;
}

static int vx_soc_temp(struct thermal_zone_device *tz, int *val)
{
	return vx_soc_leer(val);
}

static const struct thermal_zone_device_ops vx_soc_ops = { .get_temp = vx_soc_temp };

static void vx_soc_work(struct work_struct *w)
{
	struct vx_soc *s = container_of(w, struct vx_soc, work);
	bool baja;
	int soc;

	if (vx_soc_leer(&soc))
		return;
	baja = soc <= s->minimo;
	if (baja == s->baja)
		return;
	s->baja = baja;
	vx_tope(Q_SOC, baja);
	dev_info(s->dev, "sweet BCL: batería %d %%, núcleos grandes %s\n", soc,
		 baja ? "al mínimo" : "sin límite");
}

static int vx_soc_aviso(struct notifier_block *nb, unsigned long ev, void *dato)
{
	struct vx_soc *s = container_of(nb, struct vx_soc, nb);
	struct power_supply *psy = dato;

	if (ev == PSY_EVENT_PROP_CHANGED && !strcmp(psy->desc->name, "battery"))
		schedule_work(&s->work);
	return NOTIFY_OK;
}

static int vx_soc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct thermal_zone_device *tz;
	struct vx_soc *s;
	int rc;

	rc = vx_tope_init();
	if (rc)
		return dev_err_probe(dev, rc, "sin cpufreq\n");
	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->dev = dev;
	if (of_property_read_u32(dev->of_node, "vortex,soc-minimo", &s->minimo))
		s->minimo = 10;
	INIT_WORK(&s->work, vx_soc_work);
	tz = devm_thermal_of_zone_register(dev, 0, s, &vx_soc_ops);
	if (IS_ERR(tz) && PTR_ERR(tz) != -ENODEV)
		return dev_err_probe(dev, PTR_ERR(tz), "zona soc\n");
	s->nb.notifier_call = vx_soc_aviso;
	rc = power_supply_reg_notifier(&s->nb);
	if (rc)
		return rc;
	vx_soc_g = s;
	schedule_work(&s->work);
	return 0;
}

static const struct of_device_id vx_soc_dt[] = {
	{ .compatible = "vortex,bcl-soc" },
	{}
};

static struct platform_driver vx_soc_driver = {
	.probe = vx_soc_probe,
	.driver = {
		.name = "vx_bcl_soc",
		.of_match_table = vx_soc_dt,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(vx_soc_driver);
