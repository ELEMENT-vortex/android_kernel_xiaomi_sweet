// SPDX-License-Identifier: GPL-2.0-only
/* sweet: ver vx_legacy_uapi.h */
#include <linux/module.h>
#include <drm/msm_drm_pp.h>
#include <drm/drm_property.h>
#include "vx_legacy_uapi.h"

bool vx_legacy_uapi = true;
module_param(vx_legacy_uapi, bool, 0444);
MODULE_PARM_DESC(vx_legacy_uapi, "aceptar structs uapi SDE del msm-4.14 (HWC del vendor)");

size_t vx_legacy_blob_old_size(size_t new_sz)
{
	if (!vx_legacy_uapi)
		return 0;
	if (new_sz == sizeof(struct drm_msm_dither))
		return VX_OLD_SZ_MSM_DITHER;
	if (new_sz == sizeof(struct drm_msm_igc_lut))
		return VX_OLD_SZ_MSM_IGC_LUT;
	if (new_sz == sizeof(struct drm_msm_pgc_lut))
		return VX_OLD_SZ_MSM_PGC_LUT;
	if (new_sz == sizeof(struct drm_msm_sixzone))
		return VX_OLD_SZ_MSM_SIXZONE;
	return 0;
}

uint64_t vx_legacy_plane_blob(struct drm_device *dev, uint64_t val, size_t new_sz,
		struct drm_property_blob **tmp)
{
	struct drm_property_blob *blob, *nb;
	size_t old_sz = vx_legacy_blob_old_size(new_sz);

	*tmp = NULL;
	if (!val || !old_sz)
		return val;
	blob = drm_property_lookup_blob(dev, val);
	if (!blob)
		return val;
	if (blob->length != old_sz) {
		drm_property_blob_put(blob);
		return val;
	}
	nb = drm_property_create_blob(dev, new_sz, NULL);
	if (IS_ERR(nb)) {
		drm_property_blob_put(blob);
		return val;
	}
	memcpy(nb->data, blob->data, old_sz);
	drm_property_blob_put(blob);
	*tmp = nb;
	return nb->base.id;
}
