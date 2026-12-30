// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: interfaz táctil de Xiaomi (xiaomi_touch.c del 4.14).
 *
 * La usan las ROM con base MIUI (HAL touchfeature: modo juego, filtro de
 * bordes, doble toque) y las AOSP que llevan hardware/xiaomi (el HAL de
 * energía arma el doble toque con el mismo ioctl). Mismos números y mismos
 * valores por defecto que el driver gt9896 de Xiaomi para el sweet.
 *
 * Diferencia a propósito: el 4.14 leía y devolvía siempre 1024 bytes del
 * puntero del ioctl, aunque el programa pasara solo dos enteros. Aquí se toca
 * únicamente lo que usa cada orden.
 */
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/device/class.h>
#include <linux/err.h>
#include <linux/freezer.h>
#include <linux/input/vx_xiaomi_touch.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

enum vx_tactil_goodix vx_tactil_goodix;
EXPORT_SYMBOL_GPL(vx_tactil_goodix);

enum {
	TF_SET_CUR_VALUE,
	TF_GET_CUR_VALUE,
	TF_GET_DEF_VALUE,
	TF_GET_MIN_VALUE,
	TF_GET_MAX_VALUE,
	TF_GET_MODE_VALUE,
	TF_RESET_MODE,
	TF_SET_LONG_VALUE,
};

enum {
	TF_GAME			= 0,
	TF_ACTIVE		= 1,
	TF_TAP_SENSITIVITY	= 2,
	TF_FOLLOW		= 3,
	TF_AIM			= 4,
	TF_TAP_STABILITY	= 5,
	TF_EXPERT		= 6,
	TF_EDGE_FILTER		= 7,
	TF_ORIENTATION		= 8,
	TF_DOUBLETAP		= 14,
	TF_NUM			= 20,
};

struct tf_mode {
	u8 def, min, max;
};

static const struct tf_mode tf_modes[TF_NUM] = {
	[TF_GAME]		= { 0, 0, 1 },
	[TF_ACTIVE]		= { 0, 0, 1 },
	[TF_TAP_SENSITIVITY]	= { 0, 0, 4 },
	[TF_FOLLOW]		= { 0, 0, 4 },
	[TF_AIM]		= { 0, 0, 4 },
	[TF_TAP_STABILITY]	= { 0, 0, 4 },
	[TF_EXPERT]		= { 1, 1, 3 },
	[TF_EDGE_FILTER]	= { 2, 0, 3 },
	[TF_ORIENTATION]	= { 0, 0, 3 },
	[TF_DOUBLETAP]		= { 0, 0, 1 },
};

struct vx_touchfeature {
	const struct vx_touchfeature_ops *ops;
	struct vx_touchfeature_info info;
	void *priv;
	struct device *dev;
	int cur[TF_NUM];
	/* Palma y proximidad por el táctil: el GT9896 del sweet no las da */
	wait_queue_head_t wait;
	bool gone;
};

/* Protege tf y sus valores; el driver táctil coge el suyo por debajo */
static DEFINE_MUTEX(tf_lock);
static struct vx_touchfeature *tf_active;

static int tf_apply(struct vx_touchfeature *tf)
{
	const int *c = tf->cur;
	u8 orient, param[2];

	/* 90° y 270°; los demás giros no cambian los bordes */
	orient = c[TF_ORIENTATION] == 1 ? 1 : c[TF_ORIENTATION] == 3 ? 2 : 0;
	param[0] = orient << 6 | c[TF_FOLLOW] << 3 | c[TF_TAP_SENSITIVITY];
	param[1] = c[TF_EDGE_FILTER] << 6 | c[TF_AIM] << 3 | c[TF_TAP_STABILITY];

	return tf->ops->set_game(tf->priv, c[TF_GAME], param);
}

static int tf_set(struct vx_touchfeature *tf, int mode, int value)
{
	const struct tf_mode *m;

	if (mode < 0 || mode >= TF_NUM)
		return -EINVAL;

	if (mode == TF_DOUBLETAP) {
		if (value >= 0)
			tf->ops->set_double_tap(tf->priv, value);
		return 0;
	}

	m = &tf_modes[mode];
	tf->cur[mode] = clamp_t(int, value, m->min, m->max);

	switch (mode) {
	case TF_EXPERT: {
		const u8 *e = tf->info.expert[tf->cur[mode] - 1];

		tf->cur[TF_TAP_SENSITIVITY] = e[0];
		tf->cur[TF_FOLLOW] = e[1];
		tf->cur[TF_AIM] = e[2];
		tf->cur[TF_TAP_STABILITY] = e[3];
		break;
	}
	case TF_GAME ... TF_TAP_STABILITY:
	case TF_EDGE_FILTER:
	case TF_ORIENTATION:
		break;
	default:
		/* Huella bajo la pantalla y demás: este teléfono no lo lleva */
		return 0;
	}

	return tf_apply(tf);
}

static int tf_get(struct vx_touchfeature *tf, int mode, int what)
{
	if (mode < 0 || mode >= TF_NUM)
		return -1;

	switch (what) {
	case TF_GET_CUR_VALUE:
		return mode == TF_DOUBLETAP ? tf->ops->get_double_tap(tf->priv) :
					      tf->cur[mode];
	case TF_GET_DEF_VALUE:
		return tf_modes[mode].def;
	case TF_GET_MIN_VALUE:
		return tf_modes[mode].min;
	case TF_GET_MAX_VALUE:
		return tf_modes[mode].max;
	}
	return -1;
}

static int tf_reset(struct vx_touchfeature *tf, int mode)
{
	int i;

	if (mode < 0 || mode >= TF_NUM)
		return -EINVAL;

	if (mode) {
		tf->cur[mode] = tf_modes[mode].def;
	} else {
		/* 0 = todos, menos el giro de la pantalla, que no ha cambiado */
		for (i = 0; i < TF_NUM; i++)
			if (i != TF_ORIENTATION)
				tf->cur[i] = tf_modes[i].def;
	}

	return tf_apply(tf);
}

static long tf_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	int __user *argp = (int __user *)arg;
	int nr = _IOC_NR(cmd);
	struct vx_touchfeature *tf;
	int v[4] = { 0 };
	int n, ret = 0;

	n = nr == TF_SET_CUR_VALUE || nr == TF_SET_LONG_VALUE ? 2 : 1;
	if (copy_from_user(v, argp, n * sizeof(int)))
		return -EFAULT;

	mutex_lock(&tf_lock);
	tf = tf_active;
	if (!tf) {
		mutex_unlock(&tf_lock);
		return -ENODEV;
	}

	n = 1;
	switch (nr) {
	case TF_SET_CUR_VALUE:
		v[0] = tf_set(tf, v[0], v[1]);
		break;
	case TF_GET_CUR_VALUE ... TF_GET_MAX_VALUE:
		v[0] = tf_get(tf, v[0], nr);
		break;
	case TF_GET_MODE_VALUE: {
		int mode = v[0];

		v[0] = tf_get(tf, mode, TF_GET_CUR_VALUE);
		v[1] = tf_get(tf, mode, TF_GET_DEF_VALUE);
		v[2] = tf_get(tf, mode, TF_GET_MIN_VALUE);
		v[3] = tf_get(tf, mode, TF_GET_MAX_VALUE);
		n = 4;
		break;
	}
	case TF_RESET_MODE:
		v[0] = tf_reset(tf, v[0]);
		break;
	case TF_SET_LONG_VALUE:
		/* El gt9896 del 4.14 tampoco lo tiene: se acepta y no hace nada */
		n = 0;
		break;
	default:
		ret = -EINVAL;
	}
	mutex_unlock(&tf_lock);

	if (!ret && n && copy_to_user(argp, v, n * sizeof(int)))
		ret = -EFAULT;

	return ret;
}

static const struct file_operations tf_fops = {
	.owner		= THIS_MODULE,
	.unlocked_ioctl	= tf_ioctl,
	.compat_ioctl	= compat_ptr_ioctl,
	.llseek		= noop_llseek,
};

static struct miscdevice tf_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "xiaomi-touch",
	.fops	= &tf_fops,
};

/*
 * El HAL de Xiaomi lee palm_sensor y p_sensor en bucle y espera a que el
 * kernel le conteste cuando cambian. Este chip no los informa nunca, igual
 * que en el 4.14: la lectura espera sin gastar, y se puede congelar.
 */
static ssize_t tf_wait_sensor(struct device *dev, char *buf)
{
	struct vx_touchfeature *tf = dev_get_drvdata(dev);
	int ret = wait_event_freezable(tf->wait, READ_ONCE(tf->gone));

	return ret ? ret : -ENODEV;
}

static ssize_t palm_sensor_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return tf_wait_sensor(dev, buf);
}

static ssize_t palm_sensor_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	int v;

	return kstrtoint(buf, 0, &v) ?: count;
}
static DEVICE_ATTR(palm_sensor, 0664, palm_sensor_show, palm_sensor_store);
static struct device_attribute dev_attr_p_sensor =
	__ATTR(p_sensor, 0664, palm_sensor_show, palm_sensor_store);

/* /sys/devices/virtual/touch/touch_dev/double_tap: lo escribe el HAL de energía */
static ssize_t double_tap_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct vx_touchfeature *tf = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", tf->ops->get_double_tap(tf->priv));
}

static ssize_t double_tap_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct vx_touchfeature *tf = dev_get_drvdata(dev);
	bool on;
	int error;

	error = kstrtobool(buf, &on);
	if (error)
		return error;

	tf->ops->set_double_tap(tf->priv, on);
	return count;
}
static DEVICE_ATTR_RW(double_tap);

static ssize_t touch_vendor_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct vx_touchfeature *tf = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%c", tf->info.touch_vendor);
}
static DEVICE_ATTR_RO(touch_vendor);

#define TF_PANEL(_nombre, _i)							\
static ssize_t _nombre##_show(struct device *dev,				\
			      struct device_attribute *attr, char *buf)		\
{										\
	struct vx_touchfeature *tf = dev_get_drvdata(dev);			\
										\
	return sysfs_emit(buf, "%c", tf->info.lockdown[_i]);			\
}										\
static DEVICE_ATTR_RO(_nombre)

TF_PANEL(panel_vendor, 0);
TF_PANEL(panel_display, 1);
TF_PANEL(panel_color, 2);

static struct attribute *tf_attrs[] = {
	&dev_attr_double_tap.attr,
	&dev_attr_palm_sensor.attr,
	&dev_attr_p_sensor.attr,
	&dev_attr_touch_vendor.attr,
	&dev_attr_panel_vendor.attr,
	&dev_attr_panel_display.attr,
	&dev_attr_panel_color.attr,
	NULL
};
ATTRIBUTE_GROUPS(tf);

static const struct class tf_class = {
	.name = "touch",
};

static int tf_lockdown_show(struct seq_file *m, void *v)
{
	struct vx_touchfeature *tf = m->private;
	int i;

	for (i = 0; i < 8; i++)
		seq_printf(m, "0x%02x%c", tf->info.lockdown[i], i < 7 ? ',' : '\n');
	return 0;
}

static int tf_fw_show(struct seq_file *m, void *v)
{
	struct vx_touchfeature *tf = m->private;
	char buf[80];

	if (tf->ops->fw_version(tf->priv, buf, sizeof(buf)) > 0)
		seq_puts(m, buf);
	return 0;
}

struct vx_touchfeature *vx_touchfeature_register(struct device *parent,
						 const struct vx_touchfeature_ops *ops,
						 const struct vx_touchfeature_info *info,
						 void *priv)
{
	struct vx_touchfeature *tf;
	int error, i;

	if (tf_active)
		return ERR_PTR(-EBUSY);

	tf = kzalloc(sizeof(*tf), GFP_KERNEL);
	if (!tf)
		return ERR_PTR(-ENOMEM);

	tf->ops = ops;
	tf->info = *info;
	tf->priv = priv;
	init_waitqueue_head(&tf->wait);
	for (i = 0; i < TF_NUM; i++)
		tf->cur[i] = tf_modes[i].def;

	error = class_register(&tf_class);
	if (error)
		goto err_free;

	tf->dev = device_create_with_groups(&tf_class, NULL, MKDEV(0, 0), tf,
					    tf_groups, "touch_dev");
	if (IS_ERR(tf->dev)) {
		error = PTR_ERR(tf->dev);
		goto err_class;
	}

	mutex_lock(&tf_lock);
	tf_active = tf;
	mutex_unlock(&tf_lock);

	error = misc_register(&tf_misc);
	if (error)
		goto err_dev;

	proc_create_single_data("tp_lockdown_info", 0444, NULL, tf_lockdown_show, tf);
	proc_create_single_data("tp_fw_version", 0444, NULL, tf_fw_show, tf);

	return tf;

err_dev:
	mutex_lock(&tf_lock);
	tf_active = NULL;
	mutex_unlock(&tf_lock);
	device_unregister(tf->dev);
err_class:
	class_unregister(&tf_class);
err_free:
	kfree(tf);
	return ERR_PTR(error);
}
EXPORT_SYMBOL_GPL(vx_touchfeature_register);

void vx_touchfeature_unregister(struct vx_touchfeature *tf)
{
	if (IS_ERR_OR_NULL(tf))
		return;

	remove_proc_entry("tp_fw_version", NULL);
	remove_proc_entry("tp_lockdown_info", NULL);
	misc_deregister(&tf_misc);
	mutex_lock(&tf_lock);
	tf_active = NULL;
	mutex_unlock(&tf_lock);
	/* Suelta a quien espere en palm_sensor; si no, borrar el nodo no acaba */
	WRITE_ONCE(tf->gone, true);
	wake_up_all(&tf->wait);
	device_unregister(tf->dev);
	class_unregister(&tf_class);
	kfree(tf);
}
EXPORT_SYMBOL_GPL(vx_touchfeature_unregister);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Interfaz táctil de Xiaomi");
