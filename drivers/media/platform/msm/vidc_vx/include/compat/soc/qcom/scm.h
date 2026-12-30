/*
 * sweet vidc_vx: scm_call2 de msm-4.14 para las dos llamadas de Venus,
 * traducidas a las de qcom_scm de 6.18:
 *  - TZBSP_VIDEO_SET_STATE (SVC_BOOT 0x0a): qcom_scm_set_remote_state
 *  - TZBSP_MEM_PROTECT_VIDEO_VAR (SVC_MP 0x08): qcom_scm_mem_protect_video_var
 */
#ifndef _VX_SOC_QCOM_SCM_H
#define _VX_SOC_QCOM_SCM_H
#include <linux/errno.h>
#include <linux/types.h>
#define SCM_SVC_BOOT		0x1
#define SCM_SVC_MP		0xc
#define SCM_SIP_FNID(s, c)	((((s) & 0xFF) << 8) | ((c) & 0xFF))
#define SCM_ARGS(...)		0
#define MAX_SCM_ARGS		10
#define SCM_VAL			0x0
struct scm_desc {
	u32 arginfo;
	u64 args[MAX_SCM_ARGS];
	u64 ret[3];
	void *extra_arg_buf;
};
int scm_call2(u32 fn_id, struct scm_desc *desc);
#endif
