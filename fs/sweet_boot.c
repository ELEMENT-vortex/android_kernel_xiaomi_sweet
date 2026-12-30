// SPDX-License-Identifier: GPL-2.0-only
/*
 * Boot services for the Xiaomi Redmi Note 10 Pro (sweet): launcher
 *
 * The ROMs of this phone ship a vendor image made for msm-4.14. Some scripts
 * adapt it to this kernel (audio, camera, mobile data, Wi-Fi...) and have to
 * run from init before the vendor HALs start. They travel in the boot ramdisk
 * and our early init leaves them in devtmpfs, which keeps its contents when
 * Android mounts its own tmpfs on /dev.
 *
 * init loads the SELinux policy once /system and /vendor are mounted and
 * before it reads its .rc files. At that point, and while init waits in
 * write(), mount devtmpfs on SWEET_DIR and run early.sh, which adds the
 * services to init.rc (see sweet/ramdisk/early.sh). It happens only
 * once, for pid 1, and before init turns SELinux enforcing on.
 */
#define pr_fmt(fmt) "sweet_boot: " fmt

#include <linux/binfmts.h>
#include <linux/cred.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/sweet_boot.h>
#include <uapi/linux/mount.h>

#include "internal.h"

#define SWEET_DIR	"/dev/.sweet"
#define SWEET_SH	SWEET_DIR "/.sweet/busybox"
#define SWEET_EARLY	SWEET_DIR "/.sweet/early.sh"

static int sweet_boot_mount(struct path *path)
{
	struct dentry *dentry;
	int err;

	dentry = start_creating_path(AT_FDCWD, SWEET_DIR, path, LOOKUP_DIRECTORY);
	if (IS_ERR(dentry))
		return PTR_ERR(dentry);
	dentry = vfs_mkdir(mnt_idmap(path->mnt), d_inode(path->dentry), dentry, 0700);
	err = PTR_ERR_OR_ZERO(dentry);
	end_creating_path(path, dentry);
	if (err)
		return err;

	err = kern_path(SWEET_DIR, LOOKUP_DIRECTORY, path);
	if (err)
		return err;
	err = path_mount("devtmpfs", path, "devtmpfs", MS_NOSUID, NULL);
	path_put(path);
	if (err)
		return err;

	/* the root of the new mount */
	return kern_path(SWEET_DIR, LOOKUP_DIRECTORY, path);
}

static int sweet_boot_exec(void *unused)
{
	static const char * const argv[] = { SWEET_SH, "sh", SWEET_EARLY, NULL };
	static const char * const envp[] = { "HOME=/", "PATH=/system/bin", NULL };
	int err;

	spin_lock_irq(&current->sighand->siglock);
	flush_signal_handlers(current, 1);
	spin_unlock_irq(&current->sighand->siglock);
	current->fs->umask = 0022;

	err = kernel_execve(SWEET_SH, argv, envp);
	if (!err)
		return 0;
	pr_err("cannot run %s: %d\n", SWEET_EARLY, err);
	do_exit((err & 0xff) << 8);
}

void sweet_boot_policy_loaded(void)
{
	static bool done;
	struct path path;
	int err, status = 0;
	pid_t pid;

	if (done || !is_global_init(current))
		return;
	done = true;

	err = sweet_boot_mount(&path);
	if (err) {
		pr_err("cannot mount %s: %d\n", SWEET_DIR, err);
		return;
	}

	pid = user_mode_thread(sweet_boot_exec, NULL, SIGCHLD);
	if (pid < 0)
		status = pid;
	else
		kernel_wait(pid, &status);
	pr_info("services prepared, status %d\n", status);

	err = path_umount(&path, MNT_DETACH);
	if (err)
		pr_warn("cannot unmount %s: %d\n", SWEET_DIR, err);
}
