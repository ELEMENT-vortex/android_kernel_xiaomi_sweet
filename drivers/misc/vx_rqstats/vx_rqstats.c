// SPDX-License-Identifier: GPL-2.0
/*
 * sweet: /sys/devices/system/cpu/cpu0/rq-stats/def_timer_ms para el
 * msm_irqbalance de vendor (en 4.14 lo daba drivers/soc/qcom/rq_stats.c).
 *
 * msm_irqbalance lo usa como espera: lee def_timer_ms, que en 4.14 bloquea
 * hasta que vence el siguiente temporizador diferible y devuelve los ms
 * transcurridos. Aquí la lectura duerme vx_rqstats.periodo_ms (interrumpible)
 * y devuelve lo dormido, lo que basta para su bucle de reequilibrado.
 */
#include <linux/module.h>
#include <linux/cpu.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>

static unsigned int periodo_ms = 1000;
module_param(periodo_ms, uint, 0644);
MODULE_PARM_DESC(periodo_ms, "espera de cada lectura de def_timer_ms");

static struct kobject *vx_rq_kobj;

static ssize_t def_timer_ms_show(struct kobject *kobj,
				 struct kobj_attribute *attr, char *buf)
{
	unsigned long t0 = jiffies;

	msleep_interruptible(periodo_ms);
	return sysfs_emit(buf, "%u\n", jiffies_to_msecs(jiffies - t0));
}

/* msm_irqbalance lo abre en lectura/escritura: se aceptan y descartan escrituras */
static ssize_t def_timer_ms_store(struct kobject *kobj,
				  struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	return count;
}

static struct kobj_attribute def_timer_ms_attr = __ATTR_RW(def_timer_ms);

static int __init vx_rqstats_init(void)
{
	struct device *cpu0 = get_cpu_device(0);
	int rc;

	if (!cpu0)
		return -ENODEV;
	vx_rq_kobj = kobject_create_and_add("rq-stats", &cpu0->kobj);
	if (!vx_rq_kobj)
		return -ENOMEM;
	rc = sysfs_create_file(vx_rq_kobj, &def_timer_ms_attr.attr);
	if (rc)
		kobject_put(vx_rq_kobj);
	return rc;
}

static void __exit vx_rqstats_exit(void)
{
	sysfs_remove_file(vx_rq_kobj, &def_timer_ms_attr.attr);
	kobject_put(vx_rq_kobj);
}

module_init(vx_rqstats_init);
module_exit(vx_rqstats_exit);
MODULE_DESCRIPTION("sweet: rq-stats/def_timer_ms para msm_irqbalance");
MODULE_LICENSE("GPL");
