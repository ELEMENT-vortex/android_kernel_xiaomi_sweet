// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: refuerzos de CPU de MIUI (msm_performance y cpu-boost del 4.14).
 *
 * El servicio de rendimiento de Qualcomm que lleva MIUI pide las frecuencias en
 * /sys/module/msm_performance/parameters/cpu_{min,max}_freq, y su script de
 * arranque pone en /sys/module/cpu_boost/parameters la frecuencia al tocar la
 * pantalla y al pulsar el botón de encendido. Sin esos nodos no hay refuerzo al
 * abrir aplicaciones ni al deslizar.
 *
 * Como en el 4.14, de cada grupo de CPU cuenta el valor de su primera CPU. Los
 * límites van por freq_qos: el tope térmico gana siempre.
 *
 * Solo existe con «vortex.miui=1».
 */
#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/soc/qcom/vx_rom.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

#define VX_ENTRE_TOQUES_US	(150 * USEC_PER_MSEC)

enum { VX_MIN, VX_MAX, VX_TOQUE, VX_BOTON, VX_TABLAS };

static unsigned int vx_khz[VX_TABLAS][NR_CPUS];
static struct freq_qos_request vx_req[3][NR_CPUS];	/* mínimo, máximo y refuerzo */
static DEFINE_MUTEX(vx_lock);

static unsigned int vx_ms = 40, vx_boton_ms = 400;
static bool vx_hay_refuerzo;
static u64 vx_ultimo;

/* Con vx_lock. Solo la primera CPU de cada grupo tiene petición */
static int vx_pedir(int cual, unsigned int cpu, unsigned int khz)
{
	struct freq_qos_request *r = &vx_req[cual][cpu];
	s32 v = min_t(unsigned int, khz, FREQ_QOS_MAX_DEFAULT_VALUE);
	struct cpufreq_policy *pol = cpufreq_cpu_get(cpu);
	int rc = 0;

	if (!pol)
		return -ENODEV;
	if (cpumask_first(pol->related_cpus) == cpu) {
		if (freq_qos_request_active(r))
			rc = freq_qos_update_request(r, v);
		else
			rc = freq_qos_add_request(&pol->constraints, r,
						  cual == VX_MAX ? FREQ_QOS_MAX : FREQ_QOS_MIN, v);
	}
	cpufreq_cpu_put(pol);
	return min(rc, 0);
}

/* «0:1804800 6:2208000», o un solo número para todas si @todas */
static int vx_leer(const char *b, unsigned int *v, cpumask_t *m, bool todas)
{
	unsigned int cpu, khz;
	int n;

	cpumask_clear(m);
	b = skip_spaces(b);
	if (todas && !strchr(b, ':')) {
		if (kstrtouint(b, 0, &khz))
			return -EINVAL;
		for_each_possible_cpu(cpu)
			v[cpu] = khz;
		cpumask_copy(m, cpu_possible_mask);
		return 0;
	}
	while (*b) {
		if (sscanf(b, "%u:%u%n", &cpu, &khz, &n) != 2 || cpu >= nr_cpu_ids)
			return -EINVAL;
		v[cpu] = khz;
		cpumask_set_cpu(cpu, m);
		b = skip_spaces(b + n);
	}
	return cpumask_empty(m) ? -EINVAL : 0;
}

static ssize_t vx_escribir(int tabla, const char *b, size_t n)
{
	unsigned int v[NR_CPUS];
	unsigned int cpu;
	cpumask_t m;
	int rc, e;

	rc = vx_leer(b, v, &m, tabla >= VX_TOQUE);
	if (rc)
		return rc;
	mutex_lock(&vx_lock);
	for_each_cpu(cpu, &m) {
		vx_khz[tabla][cpu] = v[cpu];
		if (tabla >= VX_TOQUE)
			continue;
		e = vx_pedir(tabla, cpu, v[cpu]);
		if (e)
			rc = e;
	}
	if (tabla >= VX_TOQUE)
		WRITE_ONCE(vx_hay_refuerzo, memchr_inv(vx_khz[VX_TOQUE], 0,
						       2 * sizeof(vx_khz[0])) != NULL);
	mutex_unlock(&vx_lock);
	return rc ? rc : n;
}

static ssize_t vx_mostrar(int tabla, char *b)
{
	unsigned int cpu;
	int n = 0;

	for_each_possible_cpu(cpu)
		n += sysfs_emit_at(b, n, "%u:%u ", cpu, READ_ONCE(vx_khz[tabla][cpu]));
	return n + sysfs_emit_at(b, n, "\n");
}

#define VX_TABLA(_nombre, _tabla)							\
static ssize_t _nombre##_show(struct kobject *k, struct kobj_attribute *a, char *b)	\
{											\
	return vx_mostrar(_tabla, b);							\
}											\
static ssize_t _nombre##_store(struct kobject *k, struct kobj_attribute *a,		\
			       const char *b, size_t n)					\
{											\
	return vx_escribir(_tabla, b, n);						\
}											\
static struct kobj_attribute _nombre##_attr = __ATTR_RW(_nombre)

VX_TABLA(cpu_min_freq, VX_MIN);
VX_TABLA(cpu_max_freq, VX_MAX);
VX_TABLA(input_boost_freq, VX_TOQUE);
VX_TABLA(powerkey_input_boost_freq, VX_BOTON);

#define VX_TIEMPO(_nombre, _var)							\
static ssize_t _nombre##_show(struct kobject *k, struct kobj_attribute *a, char *b)	\
{											\
	return sysfs_emit(b, "%u\n", READ_ONCE(_var));					\
}											\
static ssize_t _nombre##_store(struct kobject *k, struct kobj_attribute *a,		\
			       const char *b, size_t n)					\
{											\
	unsigned int v;									\
	int rc = kstrtouint(b, 0, &v);							\
											\
	if (rc)										\
		return rc;								\
	WRITE_ONCE(_var, min(v, 5000U));						\
	return n;									\
}											\
static struct kobj_attribute _nombre##_attr = __ATTR_RW(_nombre)

VX_TIEMPO(input_boost_ms, vx_ms);
VX_TIEMPO(powerkey_input_boost_ms, vx_boton_ms);

static struct attribute *vx_perf_attrs[] = {
	&cpu_min_freq_attr.attr,
	&cpu_max_freq_attr.attr,
	NULL
};
static const struct attribute_group vx_perf_group = { .attrs = vx_perf_attrs };

static struct attribute *vx_boost_attrs[] = {
	&input_boost_freq_attr.attr,
	&input_boost_ms_attr.attr,
	&powerkey_input_boost_freq_attr.attr,
	&powerkey_input_boost_ms_attr.attr,
	NULL
};
static const struct attribute_group vx_boost_group = { .attrs = vx_boost_attrs };

static void vx_quitar(struct work_struct *w)
{
	unsigned int cpu;

	mutex_lock(&vx_lock);
	for_each_possible_cpu(cpu)
		if (freq_qos_request_active(&vx_req[VX_TOQUE][cpu]))
			freq_qos_update_request(&vx_req[VX_TOQUE][cpu], 0);
	mutex_unlock(&vx_lock);
}
static DECLARE_DELAYED_WORK(vx_quitar_work, vx_quitar);

static void vx_reforzar(int tabla, unsigned int ms)
{
	unsigned int cpu;

	if (!ms)
		return;
	cancel_delayed_work_sync(&vx_quitar_work);
	mutex_lock(&vx_lock);
	for_each_possible_cpu(cpu)
		if (vx_khz[tabla][cpu] || freq_qos_request_active(&vx_req[VX_TOQUE][cpu]))
			vx_pedir(VX_TOQUE, cpu, vx_khz[tabla][cpu]);
	mutex_unlock(&vx_lock);
	queue_delayed_work(system_highpri_wq, &vx_quitar_work, msecs_to_jiffies(ms));
}

static void vx_toque(struct work_struct *w)
{
	vx_reforzar(VX_TOQUE, READ_ONCE(vx_ms));
}
static DECLARE_WORK(vx_toque_work, vx_toque);

static void vx_boton(struct work_struct *w)
{
	vx_reforzar(VX_BOTON, READ_ONCE(vx_boton_ms));
}
static DECLARE_WORK(vx_boton_work, vx_boton);

static void vx_ev(struct input_handle *h, unsigned int tipo, unsigned int cod, int val)
{
	u64 ahora;

	if (!READ_ONCE(vx_hay_refuerzo))
		return;
	ahora = ktime_to_us(ktime_get());
	if (ahora - vx_ultimo < VX_ENTRE_TOQUES_US)
		return;
	vx_ultimo = ahora;
	queue_work(system_highpri_wq,
		   tipo == EV_KEY && cod == KEY_POWER ? &vx_boton_work : &vx_toque_work);
}

static int vx_ev_connect(struct input_handler *handler, struct input_dev *dev,
			 const struct input_device_id *id)
{
	struct input_handle *h = kzalloc(sizeof(*h), GFP_KERNEL);
	int rc;

	if (!h)
		return -ENOMEM;
	h->dev = dev;
	h->handler = handler;
	h->name = "vx_miui_perf";
	rc = input_register_handle(h);
	if (rc)
		goto libre;
	rc = input_open_device(h);
	if (!rc)
		return 0;
	input_unregister_handle(h);
libre:
	kfree(h);
	return rc;
}

static void vx_ev_disconnect(struct input_handle *h)
{
	input_close_device(h);
	input_unregister_handle(h);
	kfree(h);
}

static const struct input_device_id vx_ev_ids[] = {
	{	/* pantalla táctil */
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT | INPUT_DEVICE_ID_MATCH_ABSBIT,
		.evbit = { BIT_MASK(EV_ABS) },
		.absbit = { [BIT_WORD(ABS_MT_POSITION_X)] =
			BIT_MASK(ABS_MT_POSITION_X) | BIT_MASK(ABS_MT_POSITION_Y) },
	},
	{	/* botón de encendido */
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT | INPUT_DEVICE_ID_MATCH_KEYBIT,
		.evbit = { BIT_MASK(EV_KEY) },
		.keybit = { [BIT_WORD(KEY_POWER)] = BIT_MASK(KEY_POWER) },
	},
	{ },
};

static struct input_handler vx_ev_handler = {
	.event		= vx_ev,
	.connect	= vx_ev_connect,
	.disconnect	= vx_ev_disconnect,
	.name		= "vx_miui_perf",
	.id_table	= vx_ev_ids,
};

/* /sys/module/<nombre>/parameters, aunque no haya un módulo con ese nombre */
static int __init vx_carpeta(const char *nombre, const struct attribute_group *g)
{
	struct module_kobject *mk = lookup_or_create_module_kobject(nombre);
	struct kobject *k = mk ? kobject_create_and_add("parameters", &mk->kobj) : NULL;

	return k ? sysfs_create_group(k, g) : -ENOMEM;
}

static int __init vx_miui_perf_init(void)
{
	unsigned int cpu;
	int rc;

	if (!vx_rom_miui)
		return 0;
	/* sin límite, como en el 4.14: hay quien lee el valor y luego lo repone */
	for_each_possible_cpu(cpu)
		vx_khz[VX_MAX][cpu] = UINT_MAX;
	rc = vx_carpeta("msm_performance", &vx_perf_group);
	if (!rc)
		rc = vx_carpeta("cpu_boost", &vx_boost_group);
	if (!rc)
		rc = input_register_handler(&vx_ev_handler);
	pr_info("sweet MIUI: refuerzos de CPU: %d\n", rc);
	return rc;
}
late_initcall(vx_miui_perf_init);
