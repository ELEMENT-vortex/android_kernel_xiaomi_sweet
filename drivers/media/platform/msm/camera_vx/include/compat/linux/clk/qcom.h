/* sweet camera_vx: clk_set_flags de msm-4.14 (sin efecto en 6.18). */
#ifndef _VX_LINUX_CLK_QCOM_H
#define _VX_LINUX_CLK_QCOM_H
#include <linux/clk.h>
enum branch_mem_flags {
	CLKFLAG_RETAIN_PERIPH,
	CLKFLAG_NORETAIN_PERIPH,
	CLKFLAG_RETAIN_MEM,
	CLKFLAG_NORETAIN_MEM,
	CLKFLAG_PERIPH_OFF_SET,
	CLKFLAG_PERIPH_OFF_CLEAR,
};
static inline int clk_set_flags(struct clk *clk, unsigned long flags) { return 0; }
#endif
