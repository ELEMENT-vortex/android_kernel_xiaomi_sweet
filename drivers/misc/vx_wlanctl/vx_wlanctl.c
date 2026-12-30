// SPDX-License-Identifier: GPL-2.0
/*
 * sweet: interfaz de control "wlan" para el HAL WiFi de QTI sobre ath10k.
 *
 * El android.hardware.wifi-service del vendor (libwifi-hal de QTI) espera el
 * driver propietario qcacld: escribe "ON"/"OFF" en /dev/wlan y el modo de
 * firmware en /sys/module/wlan/parameters/fwpath, y comprueba en /proc/modules
 * que haya un módulo "wlan". Con ath10k_snoc nada de eso existe y el HAL no
 * arranca. Este módulo, llamado wlan, ofrece esas interfaces y acepta las
 * órdenes: ath10k ya crea wlan0 al cargarse y no necesita más.
 */
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/uaccess.h>

static char fwpath[64];
module_param_string(fwpath, fwpath, sizeof(fwpath), 0664);
MODULE_PARM_DESC(fwpath, "modo de firmware pedido por el HAL (STA/AP/P2P), solo informativo");

static char estado[8] = "OFF";

static ssize_t vx_wlan_write(struct file *f, const char __user *buf,
			     size_t len, loff_t *pos)
{
	char tmp[8] = {};
	size_t n = min(len, sizeof(tmp) - 1);

	if (copy_from_user(tmp, buf, n))
		return -EFAULT;
	strim(tmp);
	if (!strcmp(tmp, "ON") || !strcmp(tmp, "OFF")) {
		strscpy(estado, tmp, sizeof(estado));
		pr_info("vx_wlan: estado del driver %s (fwpath=%s)\n", estado, fwpath);
	} else {
		pr_info("vx_wlan: orden ignorada '%s'\n", tmp);
	}
	return len;
}

static ssize_t vx_wlan_read(struct file *f, char __user *buf, size_t len,
			    loff_t *pos)
{
	return simple_read_from_buffer(buf, len, pos, estado, strlen(estado));
}

static const struct file_operations vx_wlan_fops = {
	.owner = THIS_MODULE,
	.write = vx_wlan_write,
	.read = vx_wlan_read,
	.llseek = noop_llseek,
};

static struct miscdevice vx_wlan_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "wlan",
	.fops = &vx_wlan_fops,
	.mode = 0660,
};

module_misc_device(vx_wlan_dev);
MODULE_DESCRIPTION("sweet: /dev/wlan y fwpath para el HAL WiFi de QTI sobre ath10k");
MODULE_LICENSE("GPL");
