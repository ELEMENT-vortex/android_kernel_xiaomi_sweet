/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sweet: lo que el rotador (sde_rotator) toma del kernel de Qualcomm y no
 * existe en ACK 6.18. La sesión de cámara segura (cambio de VMID por SCM) no
 * se admite: se rechaza en sde_rotator_secure_session_ctrl().
 */
#ifndef _VX_ROT_COMPAT_H_
#define _VX_ROT_COMPAT_H_

#include <linux/device.h>
#include <linux/dma-mapping.h>

#ifndef DMA_ATTR_DELAYED_UNMAP
#define DMA_ATTR_DELAYED_UNMAP 0
#endif

#define SID_ACQUIRE 0
#define SID_RELEASE 1
/* Los contextos del SMMU quedan siempre enganchados en 6.18 */
static inline int qcom_iommu_sid_switch(struct device *dev, int op)
{
	return 0;
}

#endif /* _VX_ROT_COMPAT_H_ */
