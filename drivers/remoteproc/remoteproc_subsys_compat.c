// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: interfaz msm_subsys de msm-4.14 sobre remoteproc.
 *
 * El vendor de sweet (RR, blobs de MIUI 14 sobre 4.14) no conoce
 * /sys/class/remoteproc: libmdmdetect enumera los periféricos en
 * /sys/bus/msm_subsys/devices/subsysN/name y pm-service los enciende
 * manteniendo abierto /dev/subsys_<nombre>.  Aquí se publica esa misma
 * interfaz y se traduce a rproc_boot()/rproc_shutdown().
 *
 * Los directorios de sysfs reproducen las rutas de 4.14
 * (/sys/devices/platform/soc/4080000.qcom,mss/subsys1, ...) para que se
 * apliquen las etiquetas genfscon del vendor (vendor_sysfs_ssr,
 * vendor_sysfs_uio_file) con SELinux en enforcing.
 */

#define pr_fmt(fmt) "sweet subsys: " fmt

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/remoteproc.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "remoteproc_internal.h"

#define VX_SUBSYS_MAX	8

/* Nombre remoteproc -> índice y directorio padre que tenían en 4.14. */
static const struct vx_subsys_map {
	const char *name;
	unsigned int index;
	const char *legacy_parent;
} vx_subsys_maps[] = {
	{ "adsp",  0, "62400000.qcom,lpass" },
	{ "modem", 1, "4080000.qcom,mss" },
	{ "cdsp",  2, "8300000.qcom,turing" },
};

struct vx_subsys {
	struct list_head node;
	struct rproc *rproc;
	const struct vx_subsys_map *map;
	struct device dev;		/* /sys/bus/msm_subsys/devices/subsysN */
	struct device *chr;		/* /dev/subsys_<nombre> */
	struct cdev cdev;
	char restart_level[16];
};

static DEFINE_MUTEX(vx_subsys_lock);
static LIST_HEAD(vx_subsys_list);
static dev_t vx_subsys_devt;
static bool vx_subsys_ready;

/*
 * Apagar el periférico cuando se cierra el último /dev/subsys_*.
 * Desactivado: en el apagado de Android, init mata pm-service y el modem
 * se paraba mientras wpa_supplicant desasociaba el WiFi (WCN3990 depende
 * del modem). ath10k quedaba sin firmware (-108), wpa_supplicant en D y,
 * a veces, la CPU 0 en hard lockup antes del sync() de init: /data perdía
 * lo escrito en los últimos segundos. El reinicio ya apaga el modem.
 */
static bool vx_subsys_stop_on_release;
module_param_named(stop_on_release, vx_subsys_stop_on_release, bool, 0644);

static struct platform_device *vx_soc_pdev;
static struct device *vx_soc_parent;	/* /sys/devices/platform/soc */
static LIST_HEAD(vx_soc_children);

struct vx_soc_child {
	struct list_head node;
	struct device dev;
};

static const struct bus_type vx_msm_subsys_bus = {
	.name = "msm_subsys",
};

static const struct class vx_subsys_class = {
	.name = "subsys",
};

static void vx_soc_child_release(struct device *dev)
{
	/* Los padres heredados viven mientras viva el kernel. */
}

/**
 * vortex_legacy_soc_child() - directorio /sys/devices/platform/soc/<name>
 * @name: nombre del nodo tal como aparecía en msm-4.14
 *
 * Devuelve un dispositivo vacío que sirve de padre para reproducir las
 * rutas de sysfs de 4.14 (y con ellas sus etiquetas SELinux).  Se crea una
 * sola vez por nombre y no se libera nunca.
 *
 * Return: el dispositivo, o un ERR_PTR.
 */
struct device *vortex_legacy_soc_child(const char *name)
{
	struct vx_soc_child *child;
	struct device *ret;
	int err;

	mutex_lock(&vx_subsys_lock);

	list_for_each_entry(child, &vx_soc_children, node) {
		if (!strcmp(dev_name(&child->dev), name)) {
			ret = &child->dev;
			goto out;
		}
	}

	/*
	 * Con el DTB heredado de 4.14 el nodo raíz ya se llama "soc" y existe
	 * /sys/devices/platform/soc; con el de 6.18 ("soc@0") hay que crearlo.
	 */
	if (!vx_soc_parent) {
		vx_soc_parent = bus_find_device_by_name(&platform_bus_type,
							NULL, "soc");
		if (!vx_soc_parent) {
			vx_soc_pdev = platform_device_register_simple("soc",
						PLATFORM_DEVID_NONE, NULL, 0);
			if (IS_ERR(vx_soc_pdev)) {
				ret = ERR_CAST(vx_soc_pdev);
				vx_soc_pdev = NULL;
				goto out;
			}
			vx_soc_parent = &vx_soc_pdev->dev;
		}
	}

	child = kzalloc(sizeof(*child), GFP_KERNEL);
	if (!child) {
		ret = ERR_PTR(-ENOMEM);
		goto out;
	}

	device_initialize(&child->dev);
	child->dev.parent = vx_soc_parent;
	child->dev.release = vx_soc_child_release;
	err = dev_set_name(&child->dev, "%s", name);
	if (!err)
		err = device_add(&child->dev);
	if (err) {
		put_device(&child->dev);
		kfree(child);
		ret = ERR_PTR(err);
		goto out;
	}

	list_add_tail(&child->node, &vx_soc_children);
	ret = &child->dev;
out:
	mutex_unlock(&vx_subsys_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(vortex_legacy_soc_child);

static struct vx_subsys *to_vx_subsys(struct device *dev)
{
	return container_of(dev, struct vx_subsys, dev);
}

static ssize_t name_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	return sysfs_emit(buf, "%s\n", to_vx_subsys(dev)->map->name);
}
static DEVICE_ATTR_RO(name);

static ssize_t state_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	const char *state;

	switch (to_vx_subsys(dev)->rproc->state) {
	case RPROC_RUNNING:
	case RPROC_ATTACHED:
		state = "ONLINE";
		break;
	case RPROC_CRASHED:
		state = "CRASHED";
		break;
	default:
		state = "OFFLINE";
		break;
	}

	return sysfs_emit(buf, "%s\n", state);
}
static DEVICE_ATTR_RO(state);

static ssize_t firmware_name_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s\n", to_vx_subsys(dev)->rproc->firmware);
}
static DEVICE_ATTR_RO(firmware_name);

static ssize_t crash_count_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", to_vx_subsys(dev)->rproc->crash_cnt);
}
static DEVICE_ATTR_RO(crash_count);

static ssize_t restart_level_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s\n", to_vx_subsys(dev)->restart_level);
}

/*
 * 4.14: SYSTEM reinicia el teléfono si el periférico cae y RELATED solo el
 * periférico.  Aquí ninguna de las dos reinicia el teléfono: RELATED deja
 * activa la recuperación de remoteproc y SYSTEM la desactiva.
 */
static ssize_t restart_level_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct vx_subsys *ss = to_vx_subsys(dev);

	if (sysfs_streq(buf, "RELATED"))
		ss->rproc->recovery_disabled = false;
	else if (sysfs_streq(buf, "SYSTEM"))
		ss->rproc->recovery_disabled = true;
	else
		return -EINVAL;

	strscpy(ss->restart_level, sysfs_streq(buf, "RELATED") ?
		"RELATED" : "SYSTEM", sizeof(ss->restart_level));
	return count;
}
static DEVICE_ATTR_RW(restart_level);

static struct attribute *vx_subsys_attrs[] = {
	&dev_attr_name.attr,
	&dev_attr_state.attr,
	&dev_attr_firmware_name.attr,
	&dev_attr_crash_count.attr,
	&dev_attr_restart_level.attr,
	NULL
};
ATTRIBUTE_GROUPS(vx_subsys);

/*
 * Como en 4.14, open() enciende el periférico y no vuelve hasta que está
 * arrancado; release() suelta ese voto.
 */
static int vx_subsys_open(struct inode *inode, struct file *filp)
{
	struct vx_subsys *ss;
	struct rproc *rproc = NULL;
	int ret;

	mutex_lock(&vx_subsys_lock);
	list_for_each_entry(ss, &vx_subsys_list, node) {
		if (ss->cdev.dev == inode->i_rdev) {
			rproc = ss->rproc;
			get_device(&rproc->dev);
			break;
		}
	}
	mutex_unlock(&vx_subsys_lock);

	if (!rproc)
		return -ENODEV;

	pr_info("%s: open de %s (pid %d), arrancando\n", rproc->name,
		current->comm, task_pid_nr(current));
	ret = rproc_boot(rproc);
	if (ret) {
		pr_err("%s: rproc_boot falló: %d\n", rproc->name, ret);
		put_device(&rproc->dev);
		return ret;
	}

	pr_info("%s: arrancado\n", rproc->name);
	filp->private_data = rproc;
	return 0;
}

static int vx_subsys_release(struct inode *inode, struct file *filp)
{
	struct rproc *rproc = filp->private_data;

	pr_info("%s: release de %s, %s\n", rproc->name, current->comm,
		vx_subsys_stop_on_release ? "soltando el voto" :
		"se mantiene encendido");
	/* rproc_del() ya apagó el periférico si se eliminó con el archivo abierto. */
	if (vx_subsys_stop_on_release && rproc->state != RPROC_DELETED)
		rproc_shutdown(rproc);
	put_device(&rproc->dev);
	return 0;
}

static const struct file_operations vx_subsys_fops = {
	.owner = THIS_MODULE,
	.open = vx_subsys_open,
	.release = vx_subsys_release,
	.llseek = noop_llseek,
};

static void vx_subsys_dev_release(struct device *dev)
{
	kfree(to_vx_subsys(dev));
}

void rproc_subsys_compat_add(struct rproc *rproc)
{
	const struct vx_subsys_map *map = NULL;
	struct device *parent;
	struct vx_subsys *ss;
	int i, ret;

	if (!vx_subsys_ready || !rproc->name)
		return;

	for (i = 0; i < ARRAY_SIZE(vx_subsys_maps); i++) {
		if (!strcmp(rproc->name, vx_subsys_maps[i].name)) {
			map = &vx_subsys_maps[i];
			break;
		}
	}
	if (!map)
		return;

	parent = vortex_legacy_soc_child(map->legacy_parent);
	if (IS_ERR(parent)) {
		pr_err("%s: sin padre %s: %ld\n", map->name, map->legacy_parent,
		       PTR_ERR(parent));
		return;
	}

	ss = kzalloc(sizeof(*ss), GFP_KERNEL);
	if (!ss)
		return;

	ss->rproc = rproc;
	ss->map = map;
	strscpy(ss->restart_level, "RELATED", sizeof(ss->restart_level));

	device_initialize(&ss->dev);
	ss->dev.bus = &vx_msm_subsys_bus;
	ss->dev.parent = parent;
	ss->dev.groups = vx_subsys_groups;
	ss->dev.release = vx_subsys_dev_release;
	ret = dev_set_name(&ss->dev, "subsys%u", map->index);
	if (!ret)
		ret = device_add(&ss->dev);
	if (ret) {
		pr_err("%s: subsys%u: %d\n", map->name, map->index, ret);
		put_device(&ss->dev);
		return;
	}

	cdev_init(&ss->cdev, &vx_subsys_fops);
	ret = cdev_add(&ss->cdev, MKDEV(MAJOR(vx_subsys_devt), map->index), 1);
	if (ret)
		goto err_dev;

	ss->chr = device_create(&vx_subsys_class, parent, ss->cdev.dev, NULL,
				"subsys_%s", map->name);
	if (IS_ERR(ss->chr)) {
		ret = PTR_ERR(ss->chr);
		goto err_cdev;
	}

	mutex_lock(&vx_subsys_lock);
	list_add_tail(&ss->node, &vx_subsys_list);
	mutex_unlock(&vx_subsys_lock);

	pr_info("%s -> subsys%u, /dev/subsys_%s\n", map->name, map->index,
		map->name);
	return;

err_cdev:
	cdev_del(&ss->cdev);
err_dev:
	pr_err("%s: /dev/subsys_%s: %d\n", map->name, map->name, ret);
	device_unregister(&ss->dev);
}

void rproc_subsys_compat_del(struct rproc *rproc)
{
	struct vx_subsys *ss, *found = NULL;

	mutex_lock(&vx_subsys_lock);
	list_for_each_entry(ss, &vx_subsys_list, node) {
		if (ss->rproc == rproc) {
			list_del(&ss->node);
			found = ss;
			break;
		}
	}
	mutex_unlock(&vx_subsys_lock);

	if (!found)
		return;

	device_destroy(&vx_subsys_class, found->cdev.dev);
	cdev_del(&found->cdev);
	device_unregister(&found->dev);
}

void rproc_init_subsys_compat(void)
{
	int ret;

	ret = bus_register(&vx_msm_subsys_bus);
	if (ret)
		goto err;

	ret = class_register(&vx_subsys_class);
	if (ret)
		goto err_bus;

	ret = alloc_chrdev_region(&vx_subsys_devt, 0, VX_SUBSYS_MAX, "subsys");
	if (ret)
		goto err_class;

	vx_subsys_ready = true;
	pr_info("interfaz msm_subsys lista\n");
	return;

err_class:
	class_unregister(&vx_subsys_class);
err_bus:
	bus_unregister(&vx_msm_subsys_bus);
err:
	pr_err("no se pudo crear la interfaz msm_subsys: %d\n", ret);
}
