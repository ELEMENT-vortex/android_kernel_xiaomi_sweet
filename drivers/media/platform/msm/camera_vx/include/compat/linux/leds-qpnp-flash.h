/*
 * sweet camera_vx: flash del PMIC (leds-qpnp-flash-v2) sin driver propio.
 * cam_flash usa disparadores LED por nombre (flash0_trigger, ...); el
 * "prepare" del regulador se da por hecho y la corriente máxima se toma
 * del DT (qcom,max-current), como en 4.14 sin limitación térmica.
 */
#ifndef _VX_LEDS_QPNP_FLASH_H
#define _VX_LEDS_QPNP_FLASH_H
#include <linux/errno.h>
#include <linux/leds.h>
#define ENABLE_REGULATOR	BIT(0)
#define DISABLE_REGULATOR	BIT(1)
#define QUERY_MAX_CURRENT	BIT(2)
#define QUERY_MAX_AVAIL_CURRENT	BIT(3)
static inline int qpnp_flash_led_prepare(struct led_trigger *trig, int options,
					 int *max_current)
{
	if ((options & (QUERY_MAX_CURRENT | QUERY_MAX_AVAIL_CURRENT)) && max_current)
		*max_current = 1500;
	return 0;
}
/* Flash por WLED (variante de sweet), tampoco portado. */
static inline int wled_flash_led_prepare(struct led_trigger *trig, int options,
					 int *max_current) { return -ENODEV; }
#endif
