// SPDX-License-Identifier: GPL-2.0-only
/* sweet vidc_vx: implementación de las API de msm-4.14 que faltan en 6.18. */
#include <linux/dma-heap.h>
#include <linux/dma-buf.h>
#include <linux/firmware.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/interconnect.h>
#include <linux/io.h>
#include <linux/ion.h>
#include <linux/msm-bus.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/slab.h>
#include <linux/soc/qcom/mdt_loader.h>
#include <soc/qcom/scm.h>
#include <soc/qcom/subsystem_restart.h>

/* ION -> dma-heap ("system" con caché, "system-uncached" sin ella). */
struct dma_buf *vx_vidc_ion_alloc(size_t len, unsigned int heap_id_mask,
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

/* msm_bus (cliente maestro/esclavo) -> ruta interconnect del subnodo. */
struct msm_bus_client_handle *vx_msm_bus_register(struct device *dev,
						  const char *name)
{
	struct icc_path *p = of_icc_get(dev, NULL);

	if (IS_ERR_OR_NULL(p)) {
		dev_err(dev, "sin ruta interconnect para el bus %s: %ld\n",
			name, PTR_ERR(p));
		return p ? ERR_CAST(p) : ERR_PTR(-ENODEV);
	}
	return (struct msm_bus_client_handle *)p;
}

int msm_bus_scale_update_bw(struct msm_bus_client_handle *cl, u64 ab, u64 ib)
{
	/* ab/ib en bytes/s; interconnect en kB/s */
	u32 avg = min_t(u64, div_u64(ab, 1000), U32_MAX);
	u32 peak = min_t(u64, div_u64(max(ab, ib), 1000), U32_MAX);

	return icc_set_bw((struct icc_path *)cl, avg, peak);
}

void msm_bus_scale_unregister(struct msm_bus_client_handle *cl)
{
	if (!IS_ERR_OR_NULL(cl))
		icc_put((struct icc_path *)cl);
}

/* scm_call2: solo las dos llamadas que hace Venus. */
#define VX_FN_VIDEO_SET_STATE	SCM_SIP_FNID(SCM_SVC_BOOT, 0xa)
#define VX_FN_MEM_PROTECT_VAR	SCM_SIP_FNID(SCM_SVC_MP, 0x8)
int scm_call2(u32 fn_id, struct scm_desc *desc)
{
	int rc;

	switch (fn_id) {
	case VX_FN_VIDEO_SET_STATE:
		rc = qcom_scm_set_remote_state(desc->args[0], desc->args[1]);
		break;
	case VX_FN_MEM_PROTECT_VAR:
		rc = qcom_scm_mem_protect_video_var(desc->args[0], desc->args[1],
						    desc->args[2], desc->args[3]);
		break;
	default:
		pr_err("vidc_vx: scm_call2 0x%x no soportada\n", fn_id);
		return -EOPNOTSUPP;
	}
	desc->ret[0] = 0;
	return rc;
}

/* PIL de Venus por TZ (PAS 9) con el cargador MDT de 6.18. */
#define VX_VENUS_PAS_ID	9
struct vx_pil {
	struct device *dev;
	phys_addr_t phys;
	size_t size;
};

void *subsystem_get_with_fwname(const char *name, const char *fw_name)
{
	struct device_node *np, *mem;
	struct platform_device *pdev;
	const struct firmware *fw;
	struct resource r;
	struct vx_pil *pil;
	phys_addr_t reloc;
	char path[64];
	void *va;
	int rc;

	/* El nodo activo es el que eligió el SKU del eFuse (vidc0 o vidc1). */
	pdev = NULL;
	for_each_compatible_node(np, NULL, "qcom,msm-vidc") {
		pdev = of_find_device_by_node(np);
		if (pdev && pdev->dev.driver)
			break;
		if (pdev)
			put_device(&pdev->dev);
		pdev = NULL;
	}
	if (!np || !pdev) {
		of_node_put(np);
		return ERR_PTR(-ENODEV);
	}
	mem = of_parse_phandle(np, "vortex,pil-region", 0);
	of_node_put(np);
	if (!mem) {
		put_device(&pdev->dev);
		return ERR_PTR(-ENODEV);
	}
	rc = of_address_to_resource(mem, 0, &r);
	of_node_put(mem);
	if (rc)
		goto err_dev;
	pil = kzalloc(sizeof(*pil), GFP_KERNEL);
	if (!pil) {
		rc = -ENOMEM;
		goto err_dev;
	}
	pil->dev = &pdev->dev;
	pil->phys = r.start;
	pil->size = resource_size(&r);

	snprintf(path, sizeof(path), "%s.mdt", fw_name);
	rc = request_firmware(&fw, path, pil->dev);
	if (rc) {
		dev_err(pil->dev, "no se pudo leer %s: %d\n", path, rc);
		goto err_pil;
	}
	va = memremap(pil->phys, pil->size, MEMREMAP_WC);
	if (!va) {
		rc = -ENOMEM;
		goto err_fw;
	}
	rc = qcom_mdt_load(pil->dev, fw, path, VX_VENUS_PAS_ID, va, pil->phys,
			   pil->size, &reloc);
	memunmap(va);
	release_firmware(fw);
	if (rc) {
		dev_err(pil->dev, "qcom_mdt_load %s: %d\n", path, rc);
		goto err_pil;
	}
	rc = qcom_scm_pas_auth_and_reset(VX_VENUS_PAS_ID);
	if (rc) {
		dev_err(pil->dev, "PAS %d auth_and_reset: %d\n", VX_VENUS_PAS_ID, rc);
		goto err_pil;
	}
	dev_info(pil->dev, "firmware %s arrancado (PAS %d, %pa)\n", name,
		 VX_VENUS_PAS_ID, &pil->phys);
	return pil;
err_fw:
	release_firmware(fw);
err_pil:
	kfree(pil);
err_dev:
	put_device(&pdev->dev);
	return ERR_PTR(rc);
}

void subsystem_put(void *cookie)
{
	struct vx_pil *pil = cookie;
	int rc;

	if (IS_ERR_OR_NULL(pil))
		return;
	rc = qcom_scm_pas_shutdown(VX_VENUS_PAS_ID);
	if (rc)
		dev_err(pil->dev, "PAS %d shutdown: %d\n", VX_VENUS_PAS_ID, rc);
	put_device(pil->dev);
	kfree(pil);
}

/* Arranque de Venus sin TZ (use_non_secure_pil): no se usa en sweet. */
struct msm_vidc_platform_resources;
struct context_bank_info;
int venus_boot_init(struct msm_vidc_platform_resources *res,
		    struct context_bank_info *cb)
{
	return -EOPNOTSUPP;
}

void venus_boot_deinit(void)
{
}
