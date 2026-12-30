/*
 * sweet camera_vx: dma_iommu_mapping de ARM (msm-4.14) sobre el dominio
 * DMA que 6.18 asigna a cada banco de contexto. Las regiones fijas
 * (firmware, compartida, secundaria, qdss) se reservan en el DT con
 * iommu-addresses para que el asignador DMA no las use, y cam_smmu las
 * mapea con iommu_map en ese mismo dominio.
 */
#ifndef _VX_ASM_DMA_IOMMU_H
#define _VX_ASM_DMA_IOMMU_H
#include <linux/iommu.h>
#include <linux/dma-mapping.h>
#include <linux/slab.h>
#include <linux/err.h>
struct dma_iommu_mapping {
	struct iommu_domain *domain;
	dma_addr_t base;
	u64 size;
};
static inline struct dma_iommu_mapping *vx_iommu_create_mapping(struct device *dev,
		dma_addr_t base, u64 size)
{
	struct dma_iommu_mapping *m;

	m = kzalloc(sizeof(*m), GFP_KERNEL);
	if (!m)
		return ERR_PTR(-ENOMEM);
	m->domain = iommu_get_domain_for_dev(dev);
	if (!m->domain) {
		kfree(m);
		return ERR_PTR(-ENODEV);
	}
	m->base = base;
	m->size = size;
	/* El hardware de cámara direcciona 32 bits; el asignador DMA queda
	 * dentro de la región io (como el mapping de ARM en 4.14). */
	dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (size)
		dev->bus_dma_limit = base + size - 1;
	return m;
}
static inline void arm_iommu_release_mapping(struct dma_iommu_mapping *m) { kfree(m); }
static inline int arm_iommu_attach_device(struct device *dev,
		struct dma_iommu_mapping *m) { return m && m->domain ? 0 : -ENODEV; }
static inline void arm_iommu_detach_device(struct device *dev) { }
#endif
