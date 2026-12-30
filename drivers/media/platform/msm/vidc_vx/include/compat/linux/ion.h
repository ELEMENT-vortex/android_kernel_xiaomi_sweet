/* sweet vidc_vx: API de kernel de ION (msm-4.14) sobre dma-heap. */
#ifndef _VX_LINUX_ION_H
#define _VX_LINUX_ION_H
#include <linux/dma-buf.h>
#include <linux/err.h>
#define ION_HEAP(bit)			(1U << (bit))
#define ION_FLAG_CACHED			1
#define ION_SYSTEM_HEAP_ID		25
#define ION_CP_MM_HEAP_ID		8
#define ION_ADSP_HEAP_ID		22
#define ION_CAMERA_HEAP_ID		20
#define ION_SECURE_DISPLAY_HEAP_ID	10
#define ION_SECURE_HEAP_ID		9
#define ION_QSECOM_HEAP_ID		27
#define ION_FLAG_SECURE			(1U << 31)
#define ION_FLAG_CP_TOUCH		(1U << 17)
#define ION_FLAG_CP_BITSTREAM		(1U << 18)
#define ION_FLAG_CP_PIXEL		(1U << 19)
#define ION_FLAG_CP_NON_PIXEL		(1U << 20)
#define ION_FLAG_CP_CAMERA		(1U << 21)
#define ION_FLAG_CP_HLOS		(1U << 22)
#define ION_FLAG_CP_SPSS_SP		(1U << 23)
#define ION_FLAG_CP_SEC_DISPLAY		(1U << 25)
#define ION_FLAG_CP_APP			(1U << 26)
#define ION_FLAG_CP_CAMERA_PREVIEW	(1U << 27)
#define ION_FLAG_CP_CDSP		(1U << 29)
#define ION_FLAG_CP_SPSS_HLOS_SHARED	(1U << 30)
struct dma_buf *vx_vidc_ion_alloc(size_t len, unsigned int heap_id_mask,
				 unsigned int flags);
#define ion_alloc(len, mask, flags) vx_vidc_ion_alloc(len, mask, flags)
#endif
