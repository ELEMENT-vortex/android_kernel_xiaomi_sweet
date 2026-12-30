/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sweet: calibración de audio de Xiaomi (ACDB). La HAL la manda por
 * /dev/msm_audio_cal y aquí queda guardada para ADM, AFE, ASM, q6core y q6voice.
 */
#ifndef __Q6CAL_H__
#define __Q6CAL_H__

#include <linux/kref.h>
#include <linux/list.h>
#include <linux/soc/qcom/apr.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/wordpart.h>

/* Los mismos números que include/uapi/linux/msm_audio_calibration.h del 4.14 */
enum q6cal_type {
	Q6CAL_CVP_VOC_RX_TOPOLOGY	= 0,
	Q6CAL_CVP_VOC_TX_TOPOLOGY	= 1,
	Q6CAL_CVP_VOCPROC_STATIC	= 2,
	Q6CAL_CVP_VOCPROC_DYNAMIC	= 3,
	Q6CAL_CVS_VOCSTRM_STATIC	= 4,
	Q6CAL_CVP_VOCDEV_CFG		= 5,
	Q6CAL_CVP_VOCPROC_STATIC_COL	= 6,
	Q6CAL_CVP_VOCPROC_DYNAMIC_COL	= 7,
	Q6CAL_CVS_VOCSTRM_STATIC_COL	= 8,
	Q6CAL_ADM_TOPOLOGY		= 9,
	Q6CAL_ADM_CUST_TOPOLOGY		= 10,
	Q6CAL_ADM_AUDPROC		= 11,
	Q6CAL_ADM_AUDVOL		= 12,
	Q6CAL_ASM_TOPOLOGY		= 13,
	Q6CAL_ASM_CUST_TOPOLOGY		= 14,
	Q6CAL_ASM_AUDSTRM		= 15,
	Q6CAL_AFE_COMMON_RX		= 16,
	Q6CAL_AFE_COMMON_TX		= 17,
	Q6CAL_AFE_FB_SPKR_PROT		= 20,
	Q6CAL_AFE_HW_DELAY		= 21,
	Q6CAL_AFE_SIDETONE		= 22,
	Q6CAL_AFE_TOPOLOGY		= 23,
	Q6CAL_AFE_CUST_TOPOLOGY		= 24,
	Q6CAL_CORE_CUSTOM_TOPOLOGIES	= 39,
	Q6CAL_AFE_SIDETONE_IIR		= 44,
	Q6CAL_TIPOS			= 50,
};

enum q6cal_path {
	Q6CAL_RX,
	Q6CAL_TX,
};

struct q6cal_adm_top {
	s32 topology, acdb_id, path, app_type, sample_rate;
};

struct q6cal_audproc {
	s32 acdb_id, path, app_type, sample_rate;
};

struct q6cal_audvol {
	s32 acdb_id, path, app_type, vol_index;
};

struct q6cal_afe {
	s32 acdb_id, path, sample_rate;
};

struct q6cal_afe_top {
	s32 topology, acdb_id, path, sample_rate;
};

struct q6cal_asm_top {
	s32 topology, app_type;
};

struct q6cal_voc_top {
	s32 topology, acdb_id;
	u32 num_channels;
	u8 channel_mapping[32];
};

struct q6cal_vocproc {
	s32 tx_acdb_id, rx_acdb_id, tx_sample_rate, rx_sample_rate;
};

struct q6cal_vocvol {
	s32 tx_acdb_id, rx_acdb_id, feature_set;
};

struct q6cal_vocdev {
	s32 tx_acdb_id, rx_acdb_id;
};

struct q6cal_col {
	u32 id, type;
	u64 na_value;
} __packed;

struct q6cal_voc_col {
	s32 table_id, tx_acdb_id, rx_acdb_id;
	u32 num_columns;
	struct q6cal_col column[20];
} __packed;

/* Una calibración guardada: no cambia; al llegar otra, se sustituye entera */
struct q6cal_blob {
	struct kref ref;
	struct list_head node;
	u32 type;
	s32 buffer;
	u64 orden;		/* crece con cada AUDIO_SET_CALIBRATION */
	size_t info_size;
	void *info;		/* struct q6cal_* según el tipo */
	size_t size;
	void *data;
};

/*
 * Memoria compartida con el ADSP para entregarle los datos: una sola, que cada
 * servicio (AVCS, ADM, AFE) mapea una vez. gen cambia si el DSP se reinicia.
 */
/*
 * Una zona por servicio, como los bloques de ION del 4.14: el DSP rechaza
 * (EFAILED) que un servicio mapee memoria que ya tiene otro.
 */
enum q6cal_shm_svc {
	Q6CAL_SHM_CORE,
	Q6CAL_SHM_ADM,
	Q6CAL_SHM_AFE,
	Q6CAL_SHM_N
};

/*
 * Los ajustes de una llamada: el DSP no los copia, los lee de la memoria
 * compartida hasta que se dan de baja. Cada bloque tiene su hueco fijo.
 */
enum q6cal_voz_bloque {
	Q6CAL_VOZ_STREAM,	/* CVS: red y códec de voz */
	Q6CAL_VOZ_DEVCFG,	/* CVP: dispositivo */
	Q6CAL_VOZ_STATIC,	/* CVP: eco, ruido, ecualización */
	Q6CAL_VOZ_DYNAMIC,	/* CVP: pasos de volumen */
	Q6CAL_VOZ_N
};

#define Q6CAL_VOZ_COL_MAX	324	/* MAX_COL_INFO_SIZE del 4.14 */

struct q6cal_voz_dato {
	u64 phys;
	u32 size;
	u32 col_size;
	u8 col[Q6CAL_VOZ_COL_MAX];
	int tx_acdb_id, rx_acdb_id;
};

struct q6cal_shm {
	u64 phys;
	u32 size;
	u32 gen;
};

/* *_CMD_SHARED_MEM_MAP_REGIONS con una región: igual en todos los servicios */
struct q6cal_map_pkt {
	struct apr_hdr hdr;
	u16 mem_pool_id;
	u16 num_regions;
	u32 property_flag;
	u32 addr_lsw;
	u32 addr_msw;
	u32 size;
} __packed;

static inline void q6cal_map_pkt_init(struct q6cal_map_pkt *p, u32 opcode,
				      u32 token, const struct q6cal_shm *shm)
{
	memset(p, 0, sizeof(*p));
	p->hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					 APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	p->hdr.pkt_size = sizeof(*p);
	p->hdr.token = token;
	p->hdr.opcode = opcode;
	p->mem_pool_id = 3;	/* ADSP_MEMORY_MAP_SHMEM8_4K_POOL */
	p->num_regions = 1;
	p->addr_lsw = lower_32_bits(shm->phys);
	p->addr_msw = upper_32_bits(shm->phys);
	p->size = shm->size;
}

#if IS_ENABLED(CONFIG_SND_SOC_QDSP6_CAL)
struct q6cal_blob *q6cal_get(enum q6cal_type type);
void q6cal_put(struct q6cal_blob *b);

int q6cal_adm_topology(int path, int *app_type, int *acdb_id);
struct q6cal_blob *q6cal_adm_data(enum q6cal_type type, int path, int app_type,
				  int acdb_id, int rate);
int q6cal_afe_topology(int path, int acdb_id);
struct q6cal_blob *q6cal_afe_data(int path, int acdb_id, int rate);
bool q6cal_con_instancia(const struct q6cal_blob *b);
bool q6cal_log_activo(void);

int q6cal_shm_init(struct device *dev, int sid);
int q6cal_shm_begin(enum q6cal_shm_svc svc, const struct q6cal_blob *b,
		    struct q6cal_shm *shm);
void q6cal_shm_end(void);

int q6cal_voz_topologia(int path, struct q6cal_voc_top *top);
int q6cal_voz_memoria(u64 *tabla, u64 *zona, u32 *size);
int q6cal_voz_carga(enum q6cal_voz_bloque bloque, struct q6cal_voz_dato *d);
bool q6cal_voz_por_vocoder(void);
#else
static inline struct q6cal_blob *q6cal_get(enum q6cal_type type) { return NULL; }
static inline void q6cal_put(struct q6cal_blob *b) { }
static inline int q6cal_adm_topology(int path, int *app_type, int *acdb_id)
{
	return -ENOENT;
}
static inline struct q6cal_blob *q6cal_adm_data(enum q6cal_type type, int path,
						int app_type, int acdb_id, int rate)
{
	return NULL;
}
static inline int q6cal_afe_topology(int path, int acdb_id) { return -ENOENT; }
static inline struct q6cal_blob *q6cal_afe_data(int path, int acdb_id, int rate)
{
	return NULL;
}
static inline bool q6cal_con_instancia(const struct q6cal_blob *b) { return false; }
static inline bool q6cal_log_activo(void) { return false; }
static inline int q6cal_shm_init(struct device *dev, int sid) { return 0; }
static inline int q6cal_shm_begin(enum q6cal_shm_svc svc, const struct q6cal_blob *b,
		    struct q6cal_shm *shm)
{
	return -ENODEV;
}
static inline void q6cal_shm_end(void) { }
static inline int q6cal_voz_topologia(int path, struct q6cal_voc_top *top)
{
	return -ENOENT;
}
static inline int q6cal_voz_memoria(u64 *tabla, u64 *zona, u32 *size)
{
	return -ENODEV;
}
static inline int q6cal_voz_carga(enum q6cal_voz_bloque bloque, struct q6cal_voz_dato *d)
{
	return -ENODEV;
}
static inline bool q6cal_voz_por_vocoder(void) { return false; }
#endif

/* Con q6cal.log=1: qué se le aplica a cada sonido */
#define q6cal_info(dev, fmt, ...)					\
do {									\
	if (q6cal_log_activo())						\
		dev_info(dev, fmt, ##__VA_ARGS__);			\
} while (0)

#endif
