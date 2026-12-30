/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _VX_TMD_H
#define _VX_TMD_H

#include <linux/types.h>

/* cpuv_restriction_cold en el módem y el ADSP; puede dormir */
#ifdef CONFIG_VORTEX_TMD
void vx_tmd_frio(bool frio);
#else
static inline void vx_tmd_frio(bool frio) { }
#endif

#endif
