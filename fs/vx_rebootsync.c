// SPDX-License-Identifier: GPL-2.0
/*
 * sweet: vaciado de los sistemas de archivos de bloque al reiniciar.
 *
 * En sweet con 6.18, archivos de /data (f2fs) escritos segundos antes de un
 * reinicio lento aparecían llenos de ceros en el arranque siguiente. El
 * sync() del apagado de init puede quedarse bloqueado en FUSE
 * (/storage/emulated) cuando vold ya no responde, y init reinicia de todas
 * formas por tiempo. Aquí, ya en reboot(2), se vacían solo los sistemas de
 * archivos con dispositivo de bloque y escribibles, en un worker con límite
 * de tiempo para no poder colgar el apagado.
 */
#include <linux/completion.h>
#include <linux/fs.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/reboot.h>
#include <linux/workqueue.h>

static unsigned int vx_rebootsync_ms = 8000;
module_param_named(timeout_ms, vx_rebootsync_ms, uint, 0644);

static DECLARE_COMPLETION(vx_rs_done);
static int vx_rs_count;

static void vx_rs_one(struct super_block *sb, void *arg)
{
	if (!sb->s_bdev || sb_rdonly(sb))
		return;
	sync_filesystem(sb);
	vx_rs_count++;
}

static void vx_rs_work(struct work_struct *w)
{
	iterate_supers(vx_rs_one, NULL);
	complete(&vx_rs_done);
}
static DECLARE_WORK(vx_rs_work_item, vx_rs_work);

static int vx_rs_notify(struct notifier_block *nb, unsigned long action,
			void *data)
{
	ktime_t t0 = ktime_get();
	unsigned long left;

	queue_work(system_unbound_wq, &vx_rs_work_item);
	left = wait_for_completion_timeout(&vx_rs_done,
					   msecs_to_jiffies(vx_rebootsync_ms));
	pr_info("sweet rebootsync: %s, %d fs, %lld ms\n",
		left ? "hecho" : "SIN TERMINAR (tiempo agotado)", vx_rs_count,
		ktime_ms_delta(ktime_get(), t0));
	return NOTIFY_DONE;
}

static struct notifier_block vx_rs_nb = {
	.notifier_call = vx_rs_notify,
	.priority = INT_MAX,
};

static int __init vx_rebootsync_init(void)
{
	return register_reboot_notifier(&vx_rs_nb);
}
late_initcall(vx_rebootsync_init);
