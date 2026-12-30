/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sweet camera_vx: compatibilidad del driver Spectra de msm-4.14 con 6.18.
 * Se incluye a la fuerza (-include) antes de cada fichero.
 *
 * Todo el driver se enlaza en un único módulo (msm_cam_vx.ko). En 4.14 era
 * built-in y cada subdriver tenía su module_init/late_initcall; aquí cada
 * uno se convierte en una función global __vx_mi_<fn>/__vx_li_<fn>, y
 * vx_cam_main.c las llama en el orden de enlace original.
 */
#ifndef _VX_CAM_COMPAT_H
#define _VX_CAM_COMPAT_H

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
#define late_initcall(fn) \
	int __init __vx_li_##fn(void); \
	int __init __vx_li_##fn(void) { return fn(); }
/* Sin descarga del módulo: las funciones de salida no se usan. */
#define module_exit(fn)



#include <linux/platform_device.h>
#include <linux/i2c.h>
#include <linux/spi/spi.h>
#include <linux/pinctrl/consumer.h>
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timer.h>
#include <linux/gpio.h>
#include <linux/of_gpio.h>
#include <linux/iommu.h>
#include <linux/timekeeping.h>
#include <linux/time.h>
#include <linux/io.h>
#include <linux/dma-mapping.h>

#define strlcpy(d, s, n)		strscpy(d, s, n)
#define kzfree(p)			kfree_sensitive(p)
#define VFL_TYPE_GRABBER		VFL_TYPE_VIDEO
#define DMA_ATTR_DELAYED_UNMAP		0
#define writel_relaxed_no_log(v, a)	writel_relaxed(v, a)
#define readl_relaxed_no_log(a)		readl_relaxed(a)
#define writel_no_log(v, a)		writel(v, a)
#define del_timer_sync(t)		timer_delete_sync(t)
#define del_timer(t)			timer_delete(t)
#define get_monotonic_boottime64(ts)	ktime_get_boottime_ts64(ts)
/* Estructuras internas (no UAPI) con timeval/timespec de 4.14. */
#define timeval				__kernel_old_timeval
/* 6.18: iommu_map/iommu_map_sg reciben gfp. */
#define iommu_map(d, i, p, s, pr)	iommu_map(d, i, p, s, pr, GFP_KERNEL)
#define iommu_map_sg(d, i, sg, n, pr)	iommu_map_sg(d, i, sg, n, pr, GFP_KERNEL)

/* API de arrays de GPIO eliminada en 6.x. */
struct gpio {
	unsigned	gpio;
	unsigned long	flags;
	const char	*label;
};
static inline int gpio_request_array(const struct gpio *array, size_t num)
{
	size_t i;
	int err;

	for (i = 0; i < num; i++, array++) {
		err = gpio_request_one(array->gpio, array->flags, array->label);
		if (err) {
			while (i--)
				gpio_free((--array)->gpio);
			return err;
		}
	}
	return 0;
}
static inline void gpio_free_array(const struct gpio *array, size_t num)
{
	while (num--)
		gpio_free((array++)->gpio);
}
static inline int of_gpio_count(const struct device_node *np)
{
	int n = of_count_phandle_with_args(np, "gpios", "#gpio-cells");

	return n < 0 ? 0 : n;
}
static inline int of_get_gpio(const struct device_node *np, int index)
{
	return of_get_named_gpio(np, "gpios", index);
}

/* 6.18: el importador no dinámico usa las variantes _unlocked. */
#include <linux/dma-buf.h>
#define dma_buf_map_attachment(a, d) dma_buf_map_attachment_unlocked(a, d)
#define dma_buf_unmap_attachment(a, s, d) dma_buf_unmap_attachment_unlocked(a, s, d)

#endif
