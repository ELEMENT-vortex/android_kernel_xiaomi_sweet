// SPDX-License-Identifier: GPL-2.0-only
/* sweet camera_vx: implementación de las API de msm-4.14 que faltan en 6.18. */
#include <linux/dma-heap.h>
#include <linux/dma-buf.h>
#include <linux/interconnect.h>
#include <linux/idr.h>
#include <linux/ion.h>
#include <linux/msm-bus.h>
#include <linux/of.h>
#include <linux/slab.h>

/* ION -> dma-heap ("system" con caché, "system-uncached" sin ella). */
struct dma_buf *vx_cam_ion_alloc(size_t len, unsigned int heap_id_mask,
				 unsigned int flags)
{
	struct dma_heap *heap = NULL;
	struct dma_buf *buf;

	if (flags & ION_FLAG_SECURE)
		return ERR_PTR(-EOPNOTSUPP);
	if (!(flags & ION_FLAG_CACHED))
		heap = dma_heap_find("system-uncached");
	if (!heap)
		heap = dma_heap_find("system");
	if (!heap)
		return ERR_PTR(-ENODEV);
	buf = dma_heap_buffer_alloc(heap, PAGE_ALIGN(len), O_RDWR | O_CLOEXEC, 0);
	dma_heap_put(heap);
	return buf;
}

/* msm_bus -> interconnect */
struct vx_bus_client {
	struct msm_bus_scale_pdata *pdata;
	struct icc_path *path;
};
static DEFINE_IDR(vx_bus_idr);
static DEFINE_MUTEX(vx_bus_lock);

struct msm_bus_scale_pdata *msm_bus_pdata_from_node(struct platform_device *pdev,
						    struct device_node *np)
{
	struct msm_bus_scale_pdata *pd;
	int nuc, nvec, i, j, len;
	const __be32 *v;

	pd = devm_kzalloc(&pdev->dev, sizeof(*pd), GFP_KERNEL);
	if (!pd)
		return NULL;
	pd->dev = &pdev->dev;
	if (of_property_read_string(np, "qcom,msm-bus,name", &pd->name))
		return NULL;
	if (of_property_read_u32(np, "qcom,msm-bus,num-cases", &nuc) ||
	    of_property_read_u32(np, "qcom,msm-bus,num-paths", &nvec) ||
	    nuc <= 0 || nvec <= 0)
		return NULL;
	pd->active_only = of_property_read_bool(np, "qcom,msm-bus,active-only");
	v = of_get_property(np, "qcom,msm-bus,vectors-KBps", &len);
	if (!v || len != nuc * nvec * 4 * sizeof(u32))
		return NULL;
	pd->num_usecases = nuc;
	pd->usecase = devm_kcalloc(&pdev->dev, nuc, sizeof(*pd->usecase), GFP_KERNEL);
	if (!pd->usecase)
		return NULL;
	for (i = 0; i < nuc; i++) {
		struct msm_bus_paths *p = &pd->usecase[i];

		p->num_paths = nvec;
		p->vectors = devm_kcalloc(&pdev->dev, nvec, sizeof(*p->vectors), GFP_KERNEL);
		if (!p->vectors)
			return NULL;
		for (j = 0; j < nvec; j++) {
			p->vectors[j].src = be32_to_cpup(v++);
			p->vectors[j].dst = be32_to_cpup(v++);
			p->vectors[j].ab = (u64)be32_to_cpup(v++) * 1000;
			p->vectors[j].ib = (u64)be32_to_cpup(v++) * 1000;
		}
	}
	return pd;
}

void msm_bus_cl_clear_pdata(struct msm_bus_scale_pdata *pdata) { }

uint32_t msm_bus_scale_register_client(struct msm_bus_scale_pdata *pdata)
{
	struct vx_bus_client *c;
	int id;

	c = kzalloc(sizeof(*c), GFP_KERNEL);
	if (!c)
		return 0;
	c->pdata = pdata;
	c->path = of_icc_get(pdata->dev, pdata->name);
	if (IS_ERR(c->path)) {
		dev_warn(pdata->dev, "camera_vx: sin ruta interconnect '%s' (%ld), voto ignorado\n",
			 pdata->name, PTR_ERR(c->path));
		c->path = NULL;
	}
	mutex_lock(&vx_bus_lock);
	id = idr_alloc(&vx_bus_idr, c, 1, 0, GFP_KERNEL);
	mutex_unlock(&vx_bus_lock);
	if (id < 0) {
		icc_put(c->path);
		kfree(c);
		return 0;
	}
	return id;
}

int msm_bus_scale_client_update_request(uint32_t cl, unsigned int index)
{
	struct vx_bus_client *c;
	u64 ab = 0, ib = 0;
	int i;

	mutex_lock(&vx_bus_lock);
	c = idr_find(&vx_bus_idr, cl);
	mutex_unlock(&vx_bus_lock);
	if (!c || index >= c->pdata->num_usecases)
		return -EINVAL;
	if (!c->path)
		return 0;
	for (i = 0; i < c->pdata->usecase[index].num_paths; i++) {
		ab += c->pdata->usecase[index].vectors[i].ab;
		ib = max(ib, c->pdata->usecase[index].vectors[i].ib);
	}
	return icc_set_bw(c->path, Bps_to_icc(ab), Bps_to_icc(ib));
}

void msm_bus_scale_unregister_client(uint32_t cl)
{
	struct vx_bus_client *c;

	mutex_lock(&vx_bus_lock);
	c = idr_remove(&vx_bus_idr, cl);
	mutex_unlock(&vx_bus_lock);
	if (c) {
		icc_put(c->path);
		kfree(c);
	}
}
