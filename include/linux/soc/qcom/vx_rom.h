/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sweet: en qué tipo de ROM se arranca. El paquete MIUI lleva
 * «vortex.miui=1» en la cmdline; el de AOSP, nada.
 */
#ifndef _VX_ROM_H_
#define _VX_ROM_H_

#include <linux/kconfig.h>
#include <linux/types.h>

extern bool vx_rom_miui;
/* androidboot.oled_wp: punto blanco del panel, medido en fábrica */
extern char vx_rom_oled_wp[20];
/* msm_drm.dsi_display0: nodo del panel que ha visto el bootloader */
extern char vx_rom_panel[64];

/* Nombre de una zona térmica como lo da el 4.14 (cpu0-thermal → cpu-0-0-usr) */
#if IS_ENABLED(CONFIG_VORTEX_PANEL_EVENT)
const char *vx_rom_zona(const char *type);
#else
static inline const char *vx_rom_zona(const char *type)
{
	return type;
}
#endif

#endif
