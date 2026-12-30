/* sweet: API compatibility for the msm-4.14 qseecom driver on 6.18. */
#ifndef __VORTEX_QSEECOM_COMPAT_H
#define __VORTEX_QSEECOM_COMPAT_H
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#define kzfree(p) kfree_sensitive(p)
#define strlcpy(d, s, n) strscpy(d, s, n)
/* Cache maintenance before handing buffers to TZ (exported by our qcom_scm). */
void qcom_scm_vortex_flush_range(const void *start, const void *end);
#define vortex_dmac_flush_range(s, e) qcom_scm_vortex_flush_range((const void *)(s), (const void *)(e))
#endif
