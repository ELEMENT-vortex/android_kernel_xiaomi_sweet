/* sweet camera_vx: scm_call2 de msm-4.14. Solo lo usa el modo seguro del
 * CSIPHY (cámara segura), que no se soporta. */
#ifndef _VX_SOC_QCOM_SCM_H
#define _VX_SOC_QCOM_SCM_H
#include <linux/errno.h>
#include <linux/types.h>
#define SCM_SVC_CAMERASS	0x18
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
static inline int scm_call2(u32 fn_id, struct scm_desc *desc) { return -EOPNOTSUPP; }
#endif
