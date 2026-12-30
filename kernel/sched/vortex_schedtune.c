// SPDX-License-Identifier: GPL-2.0
/*
 * sweet: compatibility "schedtune" cgroup v1 controller for vendor userspace
 * written for 4.x Android kernels. By default it only stores the values it is
 * given and does not change scheduling: ROMs for 6.x boost through uclamp.
 *
 * Some ROMs (crDroid 13.2) keep the foreground apps only in schedtune and ask
 * for their touch boost there. With vortex_schedtune.aplicar=1 the boost of the
 * group becomes a floor for the UCLAMP_MIN of its tasks (40 % = 410 of 1024).
 * Userspace turns it on only when the powerhint of the ROM uses this node; the
 * hook is not even registered until then. A new value reaches each task the
 * next time it wakes up.
 */
#include <linux/cgroup.h>
#include <linux/err.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <trace/hooks/sched.h>
#include "sched.h"
#include "autogroup.h"

struct vortex_st {
	struct cgroup_subsys_state css;
	s64 boost;
	u64 prefer_idle;
	u64 colocate;
	u64 no_override;
	u64 enabled;
};

static inline struct vortex_st *css_st(struct cgroup_subsys_state *css)
{
	return container_of(css, struct vortex_st, css);
}

static struct cgroup_subsys_state *
st_css_alloc(struct cgroup_subsys_state *parent)
{
	struct vortex_st *st = kzalloc(sizeof(*st), GFP_KERNEL);

	if (!st)
		return ERR_PTR(-ENOMEM);
	st->enabled = 1;
	return &st->css;
}

static void st_css_free(struct cgroup_subsys_state *css)
{
	kfree(css_st(css));
}

static s64 boost_read(struct cgroup_subsys_state *css, struct cftype *cft)
{
	return css_st(css)->boost;
}

static int boost_write(struct cgroup_subsys_state *css, struct cftype *cft, s64 v)
{
	if (v < -100 || v > 100)
		return -EINVAL;
	WRITE_ONCE(css_st(css)->boost, v);
	return 0;
}

#define ST_U64(name, field)						\
static u64 name##_read(struct cgroup_subsys_state *css, struct cftype *cft) \
{ return css_st(css)->field; }						\
static int name##_write(struct cgroup_subsys_state *css, struct cftype *cft, u64 v) \
{ css_st(css)->field = v; return 0; }

ST_U64(prefer_idle, prefer_idle)
ST_U64(colocate, colocate)
ST_U64(no_override, no_override)
ST_U64(enabled, enabled)

static struct cftype st_files[] = {
	{ .name = "boost", .read_s64 = boost_read, .write_s64 = boost_write },
	{ .name = "prefer_idle", .read_u64 = prefer_idle_read, .write_u64 = prefer_idle_write },
	{ .name = "colocate", .read_u64 = colocate_read, .write_u64 = colocate_write },
	{ .name = "sched_boost_no_override", .read_u64 = no_override_read, .write_u64 = no_override_write },
	{ .name = "sched_boost_enabled", .read_u64 = enabled_read, .write_u64 = enabled_write },
	{ }	/* terminate */
};

struct cgroup_subsys schedtune_cgrp_subsys = {
	.css_alloc	= st_css_alloc,
	.css_free	= st_css_free,
	.legacy_cftypes	= st_files,
};

#if defined(CONFIG_UCLAMP_TASK_GROUP) && defined(CONFIG_ANDROID_VENDOR_HOOKS)
static bool aplicar;

/* Same limits as uclamp_tg_restrict(), with the boost as an extra floor */
static void st_uclamp_eff_get(void *data, struct task_struct *p,
			      enum uclamp_id clamp_id, struct uclamp_se *uc_max,
			      struct uclamp_se *uc_eff, int *ret)
{
	unsigned int pide = p->uclamp_req[UCLAMP_MIN].value;
	unsigned int tope = min_t(unsigned int, p->uclamp_req[UCLAMP_MAX].value,
				  uc_max->value);
	struct task_group *tg = task_group(p);
	unsigned int piso;
	s64 boost;

	if (clamp_id != UCLAMP_MIN || *ret || !READ_ONCE(aplicar))
		return;

	scoped_guard(rcu)
		boost = READ_ONCE(css_st(task_css_check(p, schedtune_cgrp_id, true))->boost);
	if (boost <= 0)
		return;

	if (tg != &root_task_group && !task_group_is_autogroup(tg)) {
		pide = clamp_t(unsigned int, pide, tg->uclamp[UCLAMP_MIN].value,
			       tg->uclamp[UCLAMP_MAX].value);
		tope = min_t(unsigned int, tope, tg->uclamp[UCLAMP_MAX].value);
	}
	piso = min_t(unsigned int, (u32)boost * SCHED_CAPACITY_SCALE / 100, tope);
	if (piso <= pide)
		return;

	uclamp_se_set(uc_eff, piso, false);
	*ret = 1;
}

static int aplicar_set(const char *val, const struct kernel_param *kp)
{
	static bool puesto;	/* a restricted hook cannot be removed */
	bool v;
	int rc = kstrtobool(val, &v);

	if (rc)
		return rc;
	if (v && !puesto) {
		rc = register_trace_android_rvh_uclamp_eff_get(st_uclamp_eff_get, NULL);
		if (rc)
			return rc;
		puesto = true;
		sched_uclamp_enable();
	}
	WRITE_ONCE(aplicar, v);
	return 0;
}

static const struct kernel_param_ops aplicar_ops = {
	.set = aplicar_set,
	.get = param_get_bool,
};
module_param_cb(aplicar, &aplicar_ops, &aplicar, 0644);
MODULE_PARM_DESC(aplicar, "Use schedtune.boost as a UCLAMP_MIN floor");
#endif
