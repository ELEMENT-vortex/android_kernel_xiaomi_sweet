// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: /sys/class/thermal/thermal_message, el buzón de Xiaomi entre Android y
 * mi_thermald (thermal_core.c de su 4.14):
 *   sconfig       perfil térmico elegido (juego, cámara, sin límites...)
 *   temp_state    aviso de teléfono caliente para las aplicaciones
 *   cpu_limits    «cpu6 1555200»: tope de frecuencia que pide mi_thermald
 *   boost         último impulso pedido por la ROM
 *   board_sensor, board_sensor_temp   sensor virtual de la carcasa
 *   screen_state  1 con la pantalla encendida
 */
#include <linux/atomic.h>
#include <linux/cpufreq.h>
#include <linux/device.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/pm_qos.h>
#include <linux/soc/qcom/panel_event_notifier.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/thermal.h>

static struct device vx_msg;
static atomic_t sconfig = ATOMIC_INIT(-1);
static atomic_t temp_state = ATOMIC_INIT(0);
static int pantalla = 1;
static DEFINE_MUTEX(vx_lock);
static char boost[128];
static char sensor_temp[128];
static const char *sensor = "invalid";

static struct freq_qos_request vx_req[NR_CPUS];

static ssize_t screen_state_show(struct device *d, struct device_attribute *a, char *b)
{
	return sysfs_emit(b, "%d\n", READ_ONCE(pantalla));
}
static struct device_attribute dev_attr_screen_state = __ATTR(screen_state, 0664,
							      screen_state_show, NULL);

static ssize_t sconfig_show(struct device *d, struct device_attribute *a, char *b)
{
	return sysfs_emit(b, "%d\n", atomic_read(&sconfig));
}

static ssize_t sconfig_store(struct device *d, struct device_attribute *a,
			     const char *b, size_t n)
{
	int v, rc = kstrtoint(b, 10, &v);

	if (rc)
		return rc;
	atomic_set(&sconfig, v);
	/* mi_thermald espera el aviso con poll() */
	sysfs_notify(&d->kobj, NULL, "sconfig");
	return n;
}
static DEVICE_ATTR(sconfig, 0664, sconfig_show, sconfig_store);

static ssize_t temp_state_show(struct device *d, struct device_attribute *a, char *b)
{
	return sysfs_emit(b, "%d\n", atomic_read(&temp_state));
}

static ssize_t temp_state_store(struct device *d, struct device_attribute *a,
				const char *b, size_t n)
{
	int v, rc = kstrtoint(b, 10, &v);

	if (rc)
		return rc;
	atomic_set(&temp_state, v);
	sysfs_notify(&d->kobj, NULL, "temp_state");
	return n;
}
static DEVICE_ATTR(temp_state, 0664, temp_state_show, temp_state_store);

static ssize_t vx_texto_show(char *b, const char *t)
{
	ssize_t n;

	mutex_lock(&vx_lock);
	n = sysfs_emit(b, "%s", t);
	mutex_unlock(&vx_lock);
	return n;
}

static void vx_texto_store(char *t, size_t max, const char *b)
{
	mutex_lock(&vx_lock);
	strscpy(t, b, max);
	mutex_unlock(&vx_lock);
}

static ssize_t boost_show(struct device *d, struct device_attribute *a, char *b)
{
	return vx_texto_show(b, boost);
}

static ssize_t boost_store(struct device *d, struct device_attribute *a,
			   const char *b, size_t n)
{
	vx_texto_store(boost, sizeof(boost), b);
	sysfs_notify(&d->kobj, NULL, "boost");
	return n;
}
static DEVICE_ATTR_RW(boost);

static ssize_t board_sensor_show(struct device *d, struct device_attribute *a, char *b)
{
	return sysfs_emit(b, "%s", sensor);
}
static struct device_attribute dev_attr_board_sensor = __ATTR(board_sensor, 0664,
							      board_sensor_show, NULL);

static ssize_t board_sensor_temp_show(struct device *d, struct device_attribute *a, char *b)
{
	return vx_texto_show(b, sensor_temp);
}

static ssize_t board_sensor_temp_store(struct device *d, struct device_attribute *a,
				       const char *b, size_t n)
{
	vx_texto_store(sensor_temp, sizeof(sensor_temp), b);
	sysfs_notify(&d->kobj, NULL, "board_sensor_temp");
	return n;
}
static DEVICE_ATTR(board_sensor_temp, 0664, board_sensor_temp_show, board_sensor_temp_store);

static ssize_t cpu_limits_show(struct device *d, struct device_attribute *a, char *b)
{
	return 0;
}

static ssize_t cpu_limits_store(struct device *d, struct device_attribute *a,
				const char *b, size_t n)
{
	struct cpufreq_policy *pol;
	unsigned int cpu, max;
	int rc = 0;

	if (sscanf(b, "cpu%u %u", &cpu, &max) != 2 || cpu >= nr_cpu_ids)
		return -EINVAL;
	pol = cpufreq_cpu_get(cpu);
	if (!pol)
		return -ENODEV;
	cpu = cpumask_first(pol->related_cpus);
	max = max(max, pol->cpuinfo.min_freq);
	mutex_lock(&vx_lock);
	if (!freq_qos_request_active(&vx_req[cpu]))
		rc = freq_qos_add_request(&pol->constraints, &vx_req[cpu], FREQ_QOS_MAX, max);
	else
		rc = freq_qos_update_request(&vx_req[cpu], max);
	mutex_unlock(&vx_lock);
	cpufreq_cpu_put(pol);
	return rc < 0 ? rc : n;
}
static struct device_attribute dev_attr_cpu_limits = __ATTR(cpu_limits, 0664,
							    cpu_limits_show, cpu_limits_store);

static struct attribute *vx_msg_attrs[] = {
	&dev_attr_screen_state.attr,
	&dev_attr_sconfig.attr,
	&dev_attr_temp_state.attr,
	&dev_attr_boost.attr,
	&dev_attr_board_sensor.attr,
	&dev_attr_board_sensor_temp.attr,
	&dev_attr_cpu_limits.attr,
	NULL
};
ATTRIBUTE_GROUPS(vx_msg);

static int vx_msg_pantalla(struct notifier_block *nb, unsigned long ev, void *p)
{
	switch (ev) {
	case DRM_PANEL_EVENT_BLANK:
	case DRM_PANEL_EVENT_BLANK_LP:
		WRITE_ONCE(pantalla, 0);
		break;
	case DRM_PANEL_EVENT_UNBLANK:
		WRITE_ONCE(pantalla, 1);
		break;
	default:
		return NOTIFY_DONE;
	}
	sysfs_notify(&vx_msg.kobj, NULL, "screen_state");
	return NOTIFY_OK;
}

static struct notifier_block vx_msg_nb = { .notifier_call = vx_msg_pantalla };

static void vx_msg_release(struct device *d)
{
}

static int __init vx_msg_init(void)
{
	struct device_node *np = of_find_node_by_name(NULL, "thermal-message");
	struct thermal_zone_device *tz;
	int rc;

	if (!np)
		return 0;
	of_property_read_string(np, "board-sensor", &sensor);
	of_node_put(np);

	/* la clase «thermal» es privada del núcleo: se toma de una zona */
	tz = thermal_zone_get_zone_by_name("cpu0-thermal");
	if (IS_ERR(tz))
		return PTR_ERR(tz);
	device_initialize(&vx_msg);
	vx_msg.class = thermal_zone_device(tz)->class;
	vx_msg.groups = vx_msg_groups;
	vx_msg.release = vx_msg_release;
	dev_set_name(&vx_msg, "thermal_message");
	rc = device_add(&vx_msg);
	if (rc) {
		put_device(&vx_msg);
		return rc;
	}
	return vx_panel_event_register(&vx_msg_nb);
}
late_initcall(vx_msg_init);
