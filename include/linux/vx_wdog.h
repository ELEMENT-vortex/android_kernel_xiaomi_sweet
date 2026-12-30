/* SPDX-License-Identifier: GPL-2.0-only */
/* sweet: lo que el guardián (drivers/watchdog/vx_wdog.c) pide a cada núcleo. */
#ifndef _LINUX_VX_WDOG_H
#define _LINUX_VX_WDOG_H

#include <linux/types.h>

struct spmi_device;
struct task_struct;

/* por dónde va un pánico, hasta que reinicia */
enum { VX_P_NADA, VX_P_GUARDA, VX_P_AVISOS, VX_P_VOLCADO, VX_P_ESPERA, VX_P_REINICIO };

#ifdef CONFIG_VORTEX_WDOG
void vx_wdog_tic(void);				/* kernel/time/timer.c */
void vx_wdog_espera(u64 *desde);		/* kernel/locking/qspinlock.c */
void vx_wdog_vecino(void);
bool vx_wdog_colgado(int cpu);
void vx_wdog_panico_guarda(void);
extern u64 vx_wdog_limite;			/* 0 = no hay ningún pánico en marcha */
void vx_wdog_paso(int paso);			/* kernel/panic.c */
void vx_wdog_encargo(void *f);			/* kernel/notifier.c */
void vx_wdog_aparcado(void);			/* arch/arm64/kernel/smp.c */
void vx_wdog_memoria(struct spmi_device *pmic);	/* drivers/power/supply/qcom_qg.c */

/* sacar lo que quedó en un núcleo que ya no atiende nada */
int vx_sched_rescata(int cpu);			/* kernel/sched/core.c */
bool vx_sched_despierta(struct task_struct *p);
int vx_smp_rescata(int cpu);			/* kernel/smp.c */
void vx_blk_rescata(int cpu);			/* block/blk-mq.c */
#else
#define vx_wdog_limite	0ULL
static inline void vx_wdog_tic(void) { }
static inline void vx_wdog_vecino(void) { }
static inline bool vx_wdog_colgado(int cpu) { return false; }
static inline void vx_wdog_panico_guarda(void) { }
static inline void vx_wdog_paso(int paso) { }
static inline void vx_wdog_encargo(void *f) { }
static inline void vx_wdog_aparcado(void) { }
static inline void vx_wdog_memoria(struct spmi_device *pmic) { }
#endif

#endif
