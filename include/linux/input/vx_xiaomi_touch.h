/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Interfaz táctil de Xiaomi (/dev/xiaomi-touch y /sys/class/touch/touch_dev)
 * separada del chip: el driver táctil que esté presente se registra aquí.
 */
#ifndef _VX_XIAOMI_TOUCH_H_
#define _VX_XIAOMI_TOUCH_H_

#include <linux/types.h>

struct device;
struct vx_touchfeature;

struct vx_touchfeature_ops {
	/*
	 * Modo juego. param: los dos bytes que espera el firmware
	 *   [0] orientación (7:6), seguimiento (5:3), sensibilidad (2:0)
	 *   [1] filtro de bordes (7:6), puntería (5:3), estabilidad (2:0)
	 */
	int (*set_game)(void *priv, bool on, const u8 param[2]);
	void (*set_double_tap)(void *priv, bool on);
	bool (*get_double_tap)(void *priv);
	/* Texto de /proc/tp_fw_version */
	int (*fw_version)(void *priv, char *buf, size_t size);
};

struct vx_touchfeature_info {
	char touch_vendor;
	/* Panel: fabricante, pantalla, color… (/proc/tp_lockdown_info) */
	u8 lockdown[8];
	/* Perfiles 1-3 del modo experto: sensibilidad, seguimiento, puntería, estabilidad */
	u8 expert[3][4];
};

/*
 * El sweet lleva un Goodix o un FocalTech en el mismo bus, con los mismos GPIO
 * de reinicio e interrupción. El Goodix prueba primero y deja aquí el resultado.
 */
enum vx_tactil_goodix {
	VX_GOODIX_SIN_PROBAR,
	VX_GOODIX_PRESENTE,
	VX_GOODIX_AUSENTE,
};

#if IS_ENABLED(CONFIG_TOUCHSCREEN_VX_XIAOMI)
extern enum vx_tactil_goodix vx_tactil_goodix;
struct vx_touchfeature *vx_touchfeature_register(struct device *parent,
						 const struct vx_touchfeature_ops *ops,
						 const struct vx_touchfeature_info *info,
						 void *priv);
void vx_touchfeature_unregister(struct vx_touchfeature *tf);
#else
static inline struct vx_touchfeature *
vx_touchfeature_register(struct device *parent, const struct vx_touchfeature_ops *ops,
			 const struct vx_touchfeature_info *info, void *priv)
{
	return NULL;
}
static inline void vx_touchfeature_unregister(struct vx_touchfeature *tf) { }
#endif

#endif
