/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sweet: compatibilidad con la uapi SDE del msm-4.14 (la que usa el HWC/libsdedrm del
 * vendor del sweet). display-driver main amplió varios structs añadiendo campos AL FINAL
 * (comprobado: los 80 campos antiguos conservan offset). El HWC antiguo pasa structs más
 * cortos: se copia el tamaño antiguo y se rellena con ceros el resto.
 * Desactivable con msm_drm.vx_legacy_uapi=0.
 */
#ifndef _VX_LEGACY_UAPI_H_
#define _VX_LEGACY_UAPI_H_

#include <linux/uaccess.h>
#include <linux/string.h>

/* Tamaños LP64 de include/uapi/drm/{sde_drm,msm_drm_pp}.h del msm-4.14 */
#define VX_OLD_SZ_SDE_SCALER_V2		408
#define VX_OLD_SZ_SDE_ROI_V1		36
#define VX_OLD_SZ_SDE_DS_CFG		24
#define VX_OLD_SDE_MAX_DS_COUNT		2
#define VX_OLD_SZ_EXT_HDR_METADATA	60
#define VX_OLD_SZ_MSM_DITHER		96
#define VX_OLD_SZ_MSM_IGC_LUT		3096
#define VX_OLD_SZ_MSM_PGC_LUT		6152
#define VX_OLD_SZ_MSM_SIXZONE		3104

extern bool vx_legacy_uapi;

/* copy_from_user tolerante: en modo legacy copia old_sz y deja a cero la cola. */
static inline unsigned long vx_copy_from_user(void *dst, const void __user *src,
		size_t new_sz, size_t old_sz)
{
	if (vx_legacy_uapi && old_sz < new_sz) {
		memset(dst, 0, new_sz);
		return copy_from_user(dst, src, old_sz);
	}
	return copy_from_user(dst, src, new_sz);
}

/* Tamaño antiguo de un blob de color dado el nuevo (0 si no cambió). */
size_t vx_legacy_blob_old_size(size_t new_sz);

struct drm_device;
struct drm_property_blob;
/*
 * Planos: si el blob de color (IGC/GC) llega con el tamaño de 4.14, crea una copia
 * rellenada con ceros al tamaño nuevo y devuelve su id (o val si no hace falta).
 * *tmp recibe la referencia a soltar tras guardar la propiedad.
 */
uint64_t vx_legacy_plane_blob(struct drm_device *dev, uint64_t val, size_t new_sz,
		struct drm_property_blob **tmp);

#endif
