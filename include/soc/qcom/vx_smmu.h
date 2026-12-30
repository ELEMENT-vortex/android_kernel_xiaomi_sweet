/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sweet: tablas de páginas de arm-smmu compartidas con una VM segura
 * (bancos con qcom,secure-vmid). Ver arm-smmu-qcom.c.
 */
#ifndef _SOC_QCOM_VX_SMMU_H
#define _SOC_QCOM_VX_SMMU_H

struct iommu_domain;

int vx_qcom_smmu_secure_sync(struct iommu_domain *domain);

#endif
