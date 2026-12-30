/* SPDX-License-Identifier: GPL-2.0-only */
/* sweet: downstream <soc/qcom/scm.h> shim for 6.18 (qcom_scm raw call). */
#ifndef __VORTEX_SOC_QCOM_SCM_SHIM_H
#define __VORTEX_SOC_QCOM_SCM_SHIM_H
#include <linux/types.h>
#include <linux/errno.h>

#define SCM_SVC_INFO		0x6
#define SCM_SVC_ES		0x10
#define SCM_SVC_TZSCHEDULER	0xFC
#define SCM_SIP_FNID(s, c) (((((s) & 0xFF) << 8) | ((c) & 0xFF)) | 0x02000000)
#define SCM_QSEEOS_FNID(s, c) (((((s) & 0xFF) << 8) | ((c) & 0xFF)) | 0x32000000)
#define SCM_SVC_ID(s) (((s) & 0xFF00) >> 8)
#define MAX_SCM_ARGS 10
#define MAX_SCM_RETS 3
enum scm_arg_types { SCM_VAL, SCM_RO, SCM_RW, SCM_BUFVAL };
#define SCM_ARGS_IMPL(num, a, b, c, d, e, f, g, h, i, j, ...) (\
	(((a) & 0x3) << 4) | (((b) & 0x3) << 6) | (((c) & 0x3) << 8) | \
	(((d) & 0x3) << 10) | (((e) & 0x3) << 12) | (((f) & 0x3) << 14) | \
	(((g) & 0x3) << 16) | (((h) & 0x3) << 18) | (((i) & 0x3) << 20) | \
	(((j) & 0x3) << 22) | ((num) & 0xf))
#define SCM_ARGS(...) SCM_ARGS_IMPL(__VA_ARGS__, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)

struct scm_desc {
	u32 arginfo;
	u64 args[MAX_SCM_ARGS];
	u64 ret[MAX_SCM_RETS];
	void *extra_arg_buf;
	u64 x5;
};

int qcom_scm_vortex_raw_call(u32 smc_id, u32 arginfo, const u64 *args,
			     unsigned int nargs, u64 *res3);

void vx_smc_enter(u32 smc_id);
void vx_smc_exit(int ret);

static inline int scm_call2(u32 cmd_id, struct scm_desc *desc)
{
	int ret;

	vx_smc_enter(cmd_id);
	ret = qcom_scm_vortex_raw_call(cmd_id, desc->arginfo, desc->args,
				       desc->arginfo & 0xf, desc->ret);
	vx_smc_exit(ret);
	return ret;
}
static inline int scm_call2_noretry(u32 cmd_id, struct scm_desc *desc)
{
	return scm_call2(cmd_id, desc);
}
static inline int scm_call2_atomic(u32 cmd_id, struct scm_desc *desc)
{
	return scm_call2(cmd_id, desc);
}
static inline bool is_scm_armv8(void) { return true; }
/* Legacy 32-bit interface is not supported on this TZ path. */
static inline int scm_call(u32 svc, u32 cmd, const void *cmd_buf, size_t cmd_len,
			   void *resp_buf, size_t resp_len) { return -EOPNOTSUPP; }
#endif
