/* SPDX-License-Identifier: GPL-2.0-only */
/* sweet: lo que comparten el cargador (SMB5), la bomba (LN8000) y el medidor (QG). */
#ifndef _VX_CARGA_H
#define _VX_CARGA_H

#include <linux/kconfig.h>
#include <linux/types.h>

#define VX_NIVEL_SIN_CARGA	15	/* último de qcom,thermal-mitigation */

/* Nivel térmico de carga, 0 a 15, que piden mi_thermald y las zonas del PMIC */
#if IS_BUILTIN(CONFIG_VORTEX_SMBX)
int vx_carga_nivel(void);
#else
static inline int vx_carga_nivel(void) { return 0; }
#endif

/* La bomba carga la batería: el SMB5 está en pausa a propósito */
#if IS_BUILTIN(CONFIG_VORTEX_LN8000)
bool vx_cp_bombeando(void);
#else
static inline bool vx_cp_bombeando(void) { return false; }
#endif

#endif
