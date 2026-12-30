// SPDX-License-Identifier: GPL-2.0-only
/* sweet vidc_vx: inicializa el shim de GDSC y el driver msm_vidc. */
#include <linux/module.h>
#include <linux/init.h>

int __vx_mi_vx_gdsc_init(void);
int __vx_mi_msm_vidc_init(void);
void __vx_me_vx_gdsc_exit(void);
void __vx_me_msm_vidc_exit(void);

/* Nivel de depuración de msm_vidc (VIDC_ERR=1, WARN=2, INFO=4, DBG=8, ...) */
extern int msm_vidc_debug;
module_param_named(vidc_debug, msm_vidc_debug, int, 0644);

static int __init vx_vidc_init(void)
{
	int rc = __vx_mi_vx_gdsc_init();

	if (rc) {
		pr_err("vidc_vx: vx_gdsc_init: %d\n", rc);
		return rc;
	}
	rc = __vx_mi_msm_vidc_init();
	if (rc)
		pr_err("vidc_vx: msm_vidc_init: %d\n", rc);
	return rc;
}
static void __exit vx_vidc_exit(void)
{
	__vx_me_msm_vidc_exit();
	__vx_me_vx_gdsc_exit();
}

#undef module_init
#define module_init(fn) static initcall_t __initcall_vx = fn; int init_module(void) __copy(fn) __attribute__((alias(#fn)));
module_init(vx_vidc_init);
#undef module_exit
#define module_exit(fn) static exitcall_t __exitcall_vx = fn; void cleanup_module(void) __copy(fn) __attribute__((alias(#fn)));
module_exit(vx_vidc_exit);

MODULE_DESCRIPTION("sweet: msm_vidc (Venus) de msm-4.14 para 6.18");
MODULE_LICENSE("GPL v2");
MODULE_IMPORT_NS("DMA_BUF");
