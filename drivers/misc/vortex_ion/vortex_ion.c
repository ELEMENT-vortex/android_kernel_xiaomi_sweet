// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: /dev/ion compatibility for msm-4.14 vendor userspace on 6.18.
 *
 * Implements the "new" ION ABI used by msm-4.14 (ION_IOC_ALLOC and
 * ION_IOC_HEAP_QUERY). Every allocation is returned as a dma-buf fd:
 *  - heaps that must be physically contiguous (qsecom, qsecom_ta, adsp,
 *    user_contig, audio) come from the default CMA area through a small
 *    dma-buf exporter in this file;
 *  - everything else goes to the "system" dma-buf heap.
 * Secure/content-protected heaps are not supported (-EOPNOTSUPP).
 */
#define pr_fmt(fmt) "vortex_ion: " fmt

#include <linux/cma.h>
#include <linux/genalloc.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/dma-map-ops.h>
#include <linux/dma-mapping.h>
#include <linux/highmem.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <asm/cacheflush.h>

/* msm-4.14 include/uapi/linux/ion.h */
struct ion_allocation_data {
	__u64 len;
	__u32 heap_id_mask;
	__u32 flags;
	__u32 fd;
	__u32 unused;
};

struct ion_heap_data {
	char name[32];
	__u32 type;
	__u32 heap_id;
	__u32 reserved0;
	__u32 reserved1;
	__u32 reserved2;
};

struct ion_heap_query {
	__u32 cnt;
	__u32 reserved0;
	__u64 heaps;
	__u32 reserved1;
	__u32 reserved2;
};

#define ION_IOC_MAGIC		'I'
#define ION_IOC_ALLOC		_IOWR(ION_IOC_MAGIC, 0, struct ion_allocation_data)
#define ION_IOC_HEAP_QUERY	_IOWR(ION_IOC_MAGIC, 8, struct ion_heap_query)

/* msm-4.14 include/uapi/linux/msm_ion.h heap ids and types */
#define ION_HEAP_TYPE_SYSTEM	0
#define ION_HEAP_TYPE_DMA	4
#define ION_SECURE_HEAP_ID	9
#define ION_SECURE_DISPLAY_HEAP_ID 10
#define ION_SPSS_HEAP_ID	13
#define ION_SECURE_CARVEOUT_HEAP_ID 14
#define ION_QSECOM_TA_HEAP_ID	19
#define ION_ADSP_HEAP_ID	22
#define ION_SYSTEM_HEAP_ID	25
#define ION_USER_CONTIG_HEAP_ID	26
#define ION_QSECOM_HEAP_ID	27
#define ION_AUDIO_HEAP_ID	28
#define ION_FLAG_SECURE		(1u << 31)

#define CONTIG_MASK (BIT(ION_QSECOM_HEAP_ID) | BIT(ION_QSECOM_TA_HEAP_ID) | \
		     BIT(ION_ADSP_HEAP_ID) | BIT(ION_USER_CONTIG_HEAP_ID) | \
		     BIT(ION_AUDIO_HEAP_ID))
#define SECURE_MASK (BIT(ION_SECURE_HEAP_ID) | BIT(ION_SECURE_DISPLAY_HEAP_ID) | \
		     BIT(ION_SPSS_HEAP_ID) | BIT(ION_SECURE_CARVEOUT_HEAP_ID))

static const struct {
	const char *name;
	u32 id;
	u32 type;
} vion_heaps[] = {
	{ "system", ION_SYSTEM_HEAP_ID, ION_HEAP_TYPE_SYSTEM },
	{ "qsecom", ION_QSECOM_HEAP_ID, ION_HEAP_TYPE_DMA },
	{ "qsecom_ta", ION_QSECOM_TA_HEAP_ID, ION_HEAP_TYPE_DMA },
	{ "adsp", ION_ADSP_HEAP_ID, ION_HEAP_TYPE_DMA },
	{ "user_contig", ION_USER_CONTIG_HEAP_ID, ION_HEAP_TYPE_DMA },
	{ "audio", ION_AUDIO_HEAP_ID, ION_HEAP_TYPE_DMA },
};

/* ---------------- contiguous (CMA) dma-buf exporter ---------------- */

struct vion_contig {
	struct cma *cma;	/* NULL: page comes from vion_qsee_pool */
	struct page *pages;	/* NULL: región no-map (sin struct page) */
	phys_addr_t phys;
	void *vaddr;
	unsigned long count;
	size_t size;
};

struct vion_attach {
	struct sg_table sgt;
};

/*
 * sweet EXPERIMENT (R54): take the whole qseecom region at boot so no
 * other kernel page ever lives in memory TZ may protect, and hand QSEE
 * buffers (ion qsecom heap + qseecom_dn coherent buffers) out of it.
 */
static bool vion_qsee_own = true;
module_param_named(qsee_own, vion_qsee_own, bool, 0444);
static struct gen_pool *vion_qsee_pool;
/*
 * sweet ARREGLO: si la región qseecom del DT es no-map (como en
 * msm-4.14), no hay alias cacheable en el mapa lineal. El pool se sirve con
 * memremap(WC) y los búferes no tienen struct page.
 */
static bool vion_qsee_nomap;

void *vion_qsee_alloc(size_t size, phys_addr_t *phys);
bool vion_qsee_free(void *va, size_t size);

void *vion_qsee_alloc(size_t size, phys_addr_t *phys)
{
	unsigned long va;

	if (!vion_qsee_pool)
		return NULL;
	va = gen_pool_alloc(vion_qsee_pool, PAGE_ALIGN(size));
	if (!va)
		return NULL;
	*phys = gen_pool_virt_to_phys(vion_qsee_pool, va);
	return (void *)va;
}
EXPORT_SYMBOL_GPL(vion_qsee_alloc);

bool vion_qsee_free(void *va, size_t size)
{
	if (!vion_qsee_pool || !gen_pool_has_addr(vion_qsee_pool, (unsigned long)va,
						  PAGE_ALIGN(size)))
		return false;
	gen_pool_free(vion_qsee_pool, (unsigned long)va, PAGE_ALIGN(size));
	return true;
}
EXPORT_SYMBOL_GPL(vion_qsee_free);

static int vion_attach(struct dma_buf *dmabuf, struct dma_buf_attachment *a)
{
	struct vion_contig *b = dmabuf->priv;
	struct vion_attach *va = kzalloc(sizeof(*va), GFP_KERNEL);
	int ret;

	if (!va)
		return -ENOMEM;
	ret = sg_alloc_table(&va->sgt, 1, GFP_KERNEL);
	if (ret) {
		kfree(va);
		return ret;
	}
	if (b->pages)
		sg_set_page(va->sgt.sgl, b->pages, b->size, 0);
	else
		va->sgt.sgl->length = b->size;	/* sin página: se mapea por recurso */
	a->priv = va;
	return 0;
}

static void vion_detach(struct dma_buf *dmabuf, struct dma_buf_attachment *a)
{
	struct vion_attach *va = a->priv;

	sg_free_table(&va->sgt);
	kfree(va);
}

static struct sg_table *vion_map(struct dma_buf_attachment *a,
				 enum dma_data_direction dir)
{
	struct vion_attach *va = a->priv;
	struct vion_contig *b = a->dmabuf->priv;
	int ret;

	if (!b->pages) {
		dma_addr_t d = dma_map_resource(a->dev, b->phys, b->size, dir,
						DMA_ATTR_SKIP_CPU_SYNC);

		if (dma_mapping_error(a->dev, d))
			return ERR_PTR(-ENOMEM);
		sg_dma_address(va->sgt.sgl) = d;
		sg_dma_len(va->sgt.sgl) = b->size;
		va->sgt.nents = 1;
		return &va->sgt;
	}
	ret = dma_map_sgtable(a->dev, &va->sgt, dir, 0);
	return ret ? ERR_PTR(ret) : &va->sgt;
}

static void vion_unmap(struct dma_buf_attachment *a, struct sg_table *sgt,
		       enum dma_data_direction dir)
{
	struct vion_contig *b = a->dmabuf->priv;

	if (!b->pages) {
		dma_unmap_resource(a->dev, sg_dma_address(sgt->sgl), b->size, dir,
				   DMA_ATTR_SKIP_CPU_SYNC);
		return;
	}
	dma_unmap_sgtable(a->dev, sgt, dir, 0);
}

static void vion_flush(struct vion_contig *b)
{
	void *va;

	if (!b->pages)	/* no-map + WC: no hay líneas cacheables que limpiar */
		return;
	va = page_address(b->pages);

	dcache_clean_inval_poc((unsigned long)va, (unsigned long)va + b->size);
}

static int vion_begin_cpu(struct dma_buf *dmabuf, enum dma_data_direction dir)
{
	vion_flush(dmabuf->priv);
	return 0;
}

static int vion_end_cpu(struct dma_buf *dmabuf, enum dma_data_direction dir)
{
	vion_flush(dmabuf->priv);
	return 0;
}

static int vion_mmap(struct dma_buf *dmabuf, struct vm_area_struct *vma)
{
	struct vion_contig *b = dmabuf->priv;
	unsigned long size = vma->vm_end - vma->vm_start;

	if ((vma->vm_pgoff << PAGE_SHIFT) + size > b->size)
		return -EINVAL;
	if (!b->pages)
		return remap_pfn_range(vma, vma->vm_start,
				       PHYS_PFN(b->phys) + vma->vm_pgoff, size,
				       pgprot_writecombine(vma->vm_page_prot));
	return remap_pfn_range(vma, vma->vm_start,
			       page_to_pfn(b->pages) + vma->vm_pgoff,
			       size, vma->vm_page_prot);
}

static int vion_vmap(struct dma_buf *dmabuf, struct iosys_map *map)
{
	struct vion_contig *b = dmabuf->priv;

	iosys_map_set_vaddr(map, b->pages ? page_address(b->pages) : b->vaddr);
	return 0;
}

static void vion_release(struct dma_buf *dmabuf)
{
	struct vion_contig *b = dmabuf->priv;

	if (b->cma)
		cma_release(b->cma, b->pages, b->count);
	else
		vion_qsee_free(b->vaddr, b->size);
	kfree(b);
}

static const struct dma_buf_ops vion_contig_ops = {
	.attach = vion_attach,
	.detach = vion_detach,
	.map_dma_buf = vion_map,
	.unmap_dma_buf = vion_unmap,
	.begin_cpu_access = vion_begin_cpu,
	.end_cpu_access = vion_end_cpu,
	.mmap = vion_mmap,
	.vmap = vion_vmap,
	.release = vion_release,
};

/*
 * msm-4.14 carves the qsecom/qsecom_ta heaps out of the qseecom_region
 * (0x9e400000 on sweet), the memory TZ expects for buffers shared with
 * QSEE apps. When that region is declared as a reusable shared-dma-pool,
 * use its CMA area for those heaps instead of the default CMA.
 */
static struct cma *vion_qsee_cma;

static int vion_find_qsee_cma(struct cma *cma, void *data)
{
	if (strstr(cma_get_name(cma), "qseecom")) {
		vion_qsee_cma = cma;
		return 1;
	}
	return 0;
}

static struct dma_buf *vion_alloc_contig(size_t len, bool qsee)
{
	DEFINE_DMA_BUF_EXPORT_INFO(exp);
	struct cma *cma = (qsee && vion_qsee_cma) ? vion_qsee_cma : dev_get_cma_area(NULL);
	struct vion_contig *b;
	struct dma_buf *dmabuf;

	if (!cma)
		return ERR_PTR(-ENODEV);
	b = kzalloc(sizeof(*b), GFP_KERNEL);
	if (!b)
		return ERR_PTR(-ENOMEM);
	b->cma = cma;
	b->size = PAGE_ALIGN(len);
	b->count = b->size >> PAGE_SHIFT;
	if (qsee && vion_qsee_pool) {
		phys_addr_t ph;
		void *va = vion_qsee_alloc(b->size, &ph);

		b->cma = NULL;
		if (!va) {
			kfree(b);
			return ERR_PTR(-ENOMEM);
		}
		b->vaddr = va;
		b->phys = ph;
		b->pages = vion_qsee_nomap ? NULL : virt_to_page(va);
	} else {
		b->pages = cma_alloc(cma, b->count, get_order(b->size) > 8 ? 8 : get_order(b->size), false);
		if (!b->pages) {
			kfree(b);
			return ERR_PTR(-ENOMEM);
		}
		b->vaddr = page_address(b->pages);
		b->phys = page_to_phys(b->pages);
	}
	if (qsee)
		pr_info_ratelimited("qsecom buf %zu bytes @ %pa (%s)\n", b->size,
				    &b->phys,
				    b->cma ? cma_get_name(cma) : (vion_qsee_nomap ? "no-map WC" : "pool propio"));
	memset(b->vaddr, 0, b->size);
	vion_flush(b);

	exp.ops = &vion_contig_ops;
	exp.size = b->size;
	exp.flags = O_RDWR;
	exp.priv = b;
	dmabuf = dma_buf_export(&exp);
	if (IS_ERR(dmabuf)) {
		if (b->cma)
			cma_release(cma, b->pages, b->count);
		else
			vion_qsee_free(b->vaddr, b->size);
		kfree(b);
	}
	return dmabuf;
}

/* ---------------- /dev/ion ---------------- */

static long vion_ioctl_alloc(void __user *arg)
{
	struct ion_allocation_data d;
	struct dma_buf *dmabuf;
	bool sys;
	int fd;

	if (copy_from_user(&d, arg, sizeof(d)))
		return -EFAULT;
	if (!d.len || !d.heap_id_mask) {
		pr_warn_ratelimited("%s: alloc len=%llu mask=0x%x flags=0x%x: -EINVAL\n",
				    current->comm, (u64)d.len, d.heap_id_mask, d.flags);
		return -EINVAL;
	}
	/*
	 * sweet (20/12): la máscara es la lista de heaps aceptables, no una
	 * petición de todos. Los códecs por software de Codec2 (media.swcodec)
	 * piden ~0 cuando debug.c2.use_dmabufheaps=0 (línea F5): se rechazaba
	 * como «segura» y mp3/aac/vorbis fallaban con NO_MEMORY (Spotify sin
	 * cargar, vídeos de Telegram/Nekogram sin abrir). Como el ION del
	 * 4.14, un heap seguro sin ION_FLAG_SECURE no sirve y se pasa al
	 * siguiente: con el heap de sistema en la máscara, se sirve de ahí.
	 */
	sys = d.heap_id_mask & BIT(ION_SYSTEM_HEAP_ID);
	if ((d.flags & ION_FLAG_SECURE) ||
	    (!sys && (d.heap_id_mask & SECURE_MASK) &&
	     !(d.heap_id_mask & CONTIG_MASK))) {
		pr_warn_ratelimited("%s: secure heap request len=%llu mask=0x%x flags=0x%x not supported\n",
				    current->comm, (u64)d.len, d.heap_id_mask, d.flags);
		return -EOPNOTSUPP;
	}

	if (!sys && (d.heap_id_mask & CONTIG_MASK)) {
		dmabuf = vion_alloc_contig(d.len, d.heap_id_mask &
					   (BIT(ION_QSECOM_HEAP_ID) | BIT(ION_QSECOM_TA_HEAP_ID)));
	} else {
		struct dma_heap *heap = dma_heap_find("system");

		if (!heap)
			return -ENODEV;
		dmabuf = dma_heap_buffer_alloc(heap, d.len, O_RDWR | O_CLOEXEC, 0);
		dma_heap_put(heap);
	}
	if (IS_ERR(dmabuf)) {
		pr_warn_ratelimited("%s: alloc len=%llu mask=0x%x flags=0x%x: %ld\n",
				    current->comm, (u64)d.len, d.heap_id_mask, d.flags,
				    PTR_ERR(dmabuf));
		return PTR_ERR(dmabuf);
	}
	pr_debug("%s: alloc len=%llu mask=0x%x flags=0x%x ok\n",
		 current->comm, (u64)d.len, d.heap_id_mask, d.flags);

	fd = dma_buf_fd(dmabuf, O_CLOEXEC);
	if (fd < 0) {
		dma_buf_put(dmabuf);
		return fd;
	}
	d.fd = fd;
	if (copy_to_user(arg, &d, sizeof(d)))
		return -EFAULT;
	return 0;
}

static long vion_ioctl_query(void __user *arg)
{
	struct ion_heap_query q;
	struct ion_heap_data hd;
	u32 i, n = ARRAY_SIZE(vion_heaps);

	if (copy_from_user(&q, arg, sizeof(q)))
		return -EFAULT;
	if (!q.heaps) {
		q.cnt = n;
	} else {
		if (q.cnt < n)
			n = q.cnt;
		for (i = 0; i < n; i++) {
			memset(&hd, 0, sizeof(hd));
			strscpy(hd.name, vion_heaps[i].name, sizeof(hd.name));
			hd.type = vion_heaps[i].type;
			hd.heap_id = vion_heaps[i].id;
			if (copy_to_user(u64_to_user_ptr(q.heaps) + i * sizeof(hd),
					 &hd, sizeof(hd)))
				return -EFAULT;
		}
		q.cnt = n;
	}
	if (copy_to_user(arg, &q, sizeof(q)))
		return -EFAULT;
	return 0;
}

static long vion_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case ION_IOC_ALLOC:
		return vion_ioctl_alloc((void __user *)arg);
	case ION_IOC_HEAP_QUERY:
		return vion_ioctl_query((void __user *)arg);
	default:
		/* libion probes legacy ION with ION_IOC_FREE: must fail with ENOTTY. */
		return -ENOTTY;
	}
}

static const struct file_operations vion_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = vion_ioctl,
	.compat_ioctl = vion_ioctl,
};

static struct miscdevice vion_dev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "ion",
	.fops = &vion_fops,
	.mode = 0664,
};

static int __init vion_init(void)
{
	int ret = misc_register(&vion_dev);

	cma_for_each_area(vion_find_qsee_cma, NULL);
	if (!vion_qsee_cma) {
		struct device_node *rmn = of_find_node_by_path("/reserved-memory"), *c;

		for_each_child_of_node(rmn, c) {
			struct reserved_mem *rm;
			void *va;

			if (!of_node_name_prefix(c, "qseecom") ||
			    !of_property_read_bool(c, "no-map"))
				continue;
			rm = of_reserved_mem_lookup(c);
			va = rm ? memremap(rm->base, rm->size, MEMREMAP_WC) : NULL;
			vion_qsee_pool = va ? gen_pool_create(PAGE_SHIFT, -1) : NULL;
			if (vion_qsee_pool &&
			    gen_pool_add_virt(vion_qsee_pool, (unsigned long)va, rm->base,
					      rm->size, -1)) {
				gen_pool_destroy(vion_qsee_pool);
				vion_qsee_pool = NULL;
			}
			vion_qsee_nomap = !!vion_qsee_pool;
			pr_info("qseecom region no-map %pa+%pa -> %s\n",
				rm ? &rm->base : &(phys_addr_t){0},
				rm ? &rm->size : &(phys_addr_t){0},
				vion_qsee_nomap ? "pool WC OK" : "FALLO");
			of_node_put(c);
			break;
		}
		of_node_put(rmn);
	}
	if (vion_qsee_cma && vion_qsee_own) {
		unsigned long n = cma_get_size(vion_qsee_cma) >> PAGE_SHIFT;
		struct page *pg = cma_alloc(vion_qsee_cma, n, 0, false);

		vion_qsee_pool = pg ? gen_pool_create(PAGE_SHIFT, -1) : NULL;
		if (vion_qsee_pool &&
		    gen_pool_add_virt(vion_qsee_pool, (unsigned long)page_address(pg),
				      page_to_phys(pg), n << PAGE_SHIFT, -1)) {
			gen_pool_destroy(vion_qsee_pool);
			vion_qsee_pool = NULL;
		}
		pr_info("qseecom region propia: %lu paginas @ %pa -> %s\n", n,
			&(phys_addr_t){ pg ? page_to_phys(pg) : 0 },
			vion_qsee_pool ? "OK" : "FALLO");
	}
	if (!ret)
		pr_info("/dev/ion compat ready (system=dma-heap, contig=CMA, qsecom=%s)\n",
			vion_qsee_cma ? cma_get_name(vion_qsee_cma) : "default CMA");
	return ret;
}
module_init(vion_init);

MODULE_DESCRIPTION("sweet ION compatibility for msm-4.14 userspace");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("DMA_BUF");
