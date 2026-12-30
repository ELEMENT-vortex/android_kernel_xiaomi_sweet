/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sweet: ¿está en marcha el sonido del ADSP? Los registros de LPASS (macros,
 * SoundWire y pines LPI) solo contestan si el ADSP los tiene encendidos. Con el
 * ADSP caído, el acceso no da error: cuelga para siempre el núcleo que lo hace.
 * Es el «dev_up» que llevan bolero, swr-mstr-ctrl y pinctrl-lpi en el 4.14.
 */
#ifndef _SOC_QCOM_VX_LPASS_H
#define _SOC_QCOM_VX_LPASS_H

#include <linux/kconfig.h>
#include <linux/types.h>

#if IS_REACHABLE(CONFIG_QCOM_APR)
bool vx_lpass_vivo(void);
#else
static inline bool vx_lpass_vivo(void)
{
	return true;
}
#endif

#endif
