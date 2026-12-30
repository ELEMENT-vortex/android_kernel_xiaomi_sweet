/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sweet vidc_vx: compatibilidad del driver msm_vidc (Venus/IRIS1) de
 * msm-4.14 con 6.18. Se incluye a la fuerza (-include) antes de cada fichero.
 *
 * Todo el driver va en un único módulo (msm_vidc_vx.ko): cada module_init
 * se convierte en __vx_mi_<fn> y vx_vidc_main.c los llama en orden.
 */
#ifndef _VX_VIDC_COMPAT_H
#define _VX_VIDC_COMPAT_H

#include <linux/module.h>
#include <linux/init.h>

#undef module_init
#undef module_exit
#undef late_initcall
#undef subsys_initcall

#define module_init(fn) \
	int __init __vx_mi_##fn(void); \
	int __init __vx_mi_##fn(void) { return fn(); }
#define subsys_initcall(fn) module_init(fn)
#define late_initcall(fn) module_init(fn)
#define module_exit(fn) \
	void __vx_me_##fn(void); \
	void __exit __vx_me_##fn(void) { fn(); }

#include <linux/platform_device.h>
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timer.h>
#include <linux/iommu.h>
#include <linux/timekeeping.h>
#include <linux/time.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/dma-mapping.h>
#include <linux/pm_qos.h>

#define strlcpy(d, s, n)		strscpy(d, s, n)
#define kzfree(p)			kfree_sensitive(p)
#define VFL_TYPE_GRABBER		VFL_TYPE_VIDEO
#define DMA_ATTR_DELAYED_UNMAP		0
#define DMA_ATTR_SKIP_ZEROING		0
#define DMA_ATTR_IOMMU_USE_UPSTREAM_HINT 0
#define DMA_ATTR_IOMMU_USE_LLC_NWA	0
#define writel_relaxed_no_log(v, a)	writel_relaxed(v, a)
#define readl_relaxed_no_log(a)		readl_relaxed(a)
#define writel_no_log(v, a)		writel(v, a)
#define del_timer_sync(t)		timer_delete_sync(t)
#define del_timer(t)			timer_delete(t)
#define get_monotonic_boottime64(ts)	ktime_get_boottime_ts64(ts)
#define timeval				__kernel_old_timeval
#define iommu_map(d, i, p, s, pr)	iommu_map(d, i, p, s, pr, GFP_KERNEL)

/* pm_qos de CPU de 4.14 -> cpu_latency_qos */
#define PM_QOS_CPU_DMA_LATENCY		1
#define pm_qos_request_active(r)	cpu_latency_qos_request_active(r)
#define pm_qos_add_request(r, c, v)	cpu_latency_qos_add_request(r, v)
#define pm_qos_update_request(r, v)	cpu_latency_qos_update_request(r, v)
#define pm_qos_remove_request(r)	cpu_latency_qos_remove_request(r)

/* 6.18: el importador no dinámico usa las variantes _unlocked. */
#include <linux/dma-buf.h>
#define dma_buf_map_attachment(a, d) dma_buf_map_attachment_unlocked(a, d)
#define dma_buf_unmap_attachment(a, s, d) dma_buf_unmap_attachment_unlocked(a, s, d)

#include <linux/version.h>
#define ioremap_nocache(a, s)		ioremap(a, s)
#define devm_ioremap_nocache(d, a, s)	devm_ioremap(d, a, s)
static inline void do_gettimeofday(struct __kernel_old_timeval *tv)
{
	struct timespec64 ts;

	ktime_get_real_ts64(&ts);
	tv->tv_sec = ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / NSEC_PER_USEC;
}
/* coresight-stm de msm (registro del firmware por STM): sin efecto */
#define stm_log_inv_ts(id, ts, data, size)	0
/* SMEM de la tabla de versiones de imagen (msm-4.14) */
#define SMEM_IMAGE_VERSION_TABLE	469
/* Constantes V4L2 propias de Qualcomm (msm-4.14) */
#include <media/vx_msm_v4l2.h>


/*
 * sweet: marcas de diagnóstico. Solo se imprimen con vx_pausa=1 (que además
 * espera 500 ms tras cada una); si no, pr_debug. Antes eran pr_info siempre:
 * dos por cada IRQ de Venus, cientos por segundo al reproducir o grabar.
 */
extern bool vx_pausa;
#define vx_marca(fmt, ...) do { \
	if (vx_pausa) { \
		pr_info("vidc_vx: " fmt "\n", ##__VA_ARGS__); \
		msleep(500); \
	} else { \
		pr_debug("vidc_vx: " fmt "\n", ##__VA_ARGS__); \
	} \
} while (0)

#endif
