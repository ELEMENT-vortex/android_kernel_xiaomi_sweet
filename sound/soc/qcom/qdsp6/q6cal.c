// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: /dev/msm_audio_cal, la puerta por la que la HAL de audio de Qualcomm
 * (libacdbloader) manda la calibración de Xiaomi (ACDB).
 *
 * En el 4.14 cada driver del ADSP guardaba sus bloques y le daba al DSP la
 * propia memoria de ION. Aquí se copian al llegar: la HAL avisa de cada cambio
 * con AUDIO_SET_CALIBRATION, así que la copia siempre está al día, no depende de
 * quién reservó la memoria y sobrevive a que el DSP se reinicie. Los drivers la
 * piden con q6cal_get(); sin HAL que la mande, no cambia nada.
 *
 * Las órdenes y las estructuras son las de msm_audio_calibration.h del 4.14.
 * Todos sus campos son de 32 bits: sirve igual para la HAL de 32 y de 64.
 */
#include <linux/compat.h>
#include <linux/crc32.h>
#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/iosys-map.h>
#include <linux/list.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include "q6cal.h"

#define CAL_MAGIC	'a'
enum {
	CAL_ALLOCATE = 200,
	CAL_DEALLOCATE,
	CAL_PREPARE,
	CAL_SET,
	CAL_GET,
	CAL_POST,
};

#define CAL_MAX_CMD	512
#define CAL_ALL_BUFFERS	(-1)	/* la HAL no puede pedirlo: se rechaza antes */
/* El mayor bloque del sweet no llega a 64 KiB; esto solo frena un tamaño absurdo */
#define CAL_MAX_DATA	SZ_1M
/* Índices de bloque que usa libacdbloader: de 0 a unos pocos por tipo */
#define CAL_MAX_BUFFERS	64
/* Calibraciones de dispositivos distintos que se recuerdan por bloque */
#define CAL_MAX_BLOBS	16
#define CAL_SHM_SIZE	SZ_64K	/* por servicio */
/* Voz: la tabla con la que el DSP mapea su zona, y la zona, un hueco por bloque */
#define CAL_VOZ_TABLA	(Q6CAL_SHM_N * CAL_SHM_SIZE)
#define CAL_VOZ_ZONA	(CAL_VOZ_TABLA + CAL_SHM_SIZE)
#define CAL_VOZ_SIZE	(Q6CAL_VOZ_N * CAL_SHM_SIZE)
/*
 * Una zona de más al final, sin usar: la IOMMU da direcciones desde arriba y el
 * DSP rechaza una zona que acabe justo en 4 GiB (0xffff0000 + 64 KiB).
 */
#define CAL_SHM_TOTAL	(CAL_VOZ_ZONA + CAL_VOZ_SIZE + CAL_SHM_SIZE)

struct cal_cmd {
	/* struct audio_cal_header */
	s32 data_size;
	s32 version;
	s32 cal_type;
	s32 cal_type_size;
	/* struct audio_cal_type_basic */
	s32 type_version;
	s32 buffer_number;
	s32 cal_size;
	s32 mem_handle;
	u8 info[];
};

#define CAL_HDR_SIZE	offsetof(struct cal_cmd, type_version)
#define CAL_BASIC_SIZE	(sizeof(struct cal_cmd) - CAL_HDR_SIZE)

struct cal_block {
	struct list_head node;
	s32 buffer;
	struct dma_buf *dmabuf;
	struct list_head blobs;
};

static struct list_head cal_blocks[Q6CAL_TIPOS];
static DEFINE_MUTEX(cal_lock);
static int cal_users;
static u64 cal_orden;
/* PER_VOCODER_CAL_BIT_MASK del 4.14: qué órdenes de voz entiende esta ACDB */
static bool cal_por_vocoder;

static bool cal_log;
module_param_named(log, cal_log, bool, 0644);
MODULE_PARM_DESC(log, "Anotar cada orden de la HAL y lo que se aplica a cada sonido");

bool q6cal_log_activo(void)
{
	return READ_ONCE(cal_log);
}
EXPORT_SYMBOL_GPL(q6cal_log_activo);

/* Qué se aplica. Se miran al abrir cada sonido: se pueden cambiar en caliente */
static bool cal_rx = true;
module_param_named(rx, cal_rx, bool, 0644);
MODULE_PARM_DESC(rx, "Topologías y ajustes de las salidas (altavoz, auricular, cascos)");
static bool cal_tx = true;
module_param_named(tx, cal_tx, bool, 0644);
MODULE_PARM_DESC(tx, "Topologías y ajustes de los micrófonos");
static bool cal_afe = true;
module_param_named(afe, cal_afe, bool, 0644);
MODULE_PARM_DESC(afe, "Topología y ajustes de los puertos AFE");

static DEFINE_MUTEX(shm_lock);
static void *shm_va;
static struct q6cal_shm shm_info;

static const char * const cal_nombres[Q6CAL_TIPOS] = {
	"CVP_VOC_RX_TOPOLOGY", "CVP_VOC_TX_TOPOLOGY", "CVP_VOCPROC_STATIC",
	"CVP_VOCPROC_DYNAMIC", "CVS_VOCSTRM_STATIC", "CVP_VOCDEV_CFG",
	"CVP_VOCPROC_STATIC_COL", "CVP_VOCPROC_DYNAMIC_COL", "CVS_VOCSTRM_STATIC_COL",
	"ADM_TOPOLOGY", "ADM_CUST_TOPOLOGY", "ADM_AUDPROC", "ADM_AUDVOL",
	"ASM_TOPOLOGY", "ASM_CUST_TOPOLOGY", "ASM_AUDSTRM",
	"AFE_COMMON_RX", "AFE_COMMON_TX", "AFE_ANC", "AFE_AANC",
	"AFE_FB_SPKR_PROT", "AFE_HW_DELAY", "AFE_SIDETONE", "AFE_TOPOLOGY",
	"AFE_CUST_TOPOLOGY", "LSM_CUST_TOPOLOGY", "LSM_TOPOLOGY", "LSM",
	"ADM_RTAC_INFO", "VOICE_RTAC_INFO", "ADM_RTAC_APR", "ASM_RTAC_APR",
	"VOICE_RTAC_APR", "MAD", "ULP_AFE", "ULP_LSM", "DTS_EAGLE",
	"AUDIO_CORE_METAINFO", "SRS_TRUMEDIA", "CORE_CUSTOM_TOPOLOGIES",
	"ADM_RTAC_AUDVOL", "ULP_LSM_TOPOLOGY_ID", "AFE_FB_SPKR_PROT_TH_VI",
	"AFE_FB_SPKR_PROT_EX_VI", "AFE_SIDETONE_IIR", "AFE_LSM_TOPOLOGY",
	"AFE_LSM_TX", "ADM_LSM_TOPOLOGY", "ADM_LSM_AUDPROC",
	"ADM_LSM_AUDPROC_PERSISTENT",
};

static void cal_blob_free(struct kref *ref)
{
	struct q6cal_blob *b = container_of(ref, struct q6cal_blob, ref);

	kvfree(b->data);
	kfree(b->info);
	kfree(b);
}

void q6cal_put(struct q6cal_blob *b)
{
	if (b)
		kref_put(&b->ref, cal_blob_free);
}
EXPORT_SYMBOL_GPL(q6cal_put);

typedef bool (*cal_match_t)(const struct q6cal_blob *b, const void *arg);

/* La más reciente de un tipo que cumpla la condición; NULL si no hay */
static struct q6cal_blob *cal_busca(u32 type, size_t info_size,
				    cal_match_t match, const void *arg)
{
	struct q6cal_blob *b, *mejor = NULL;
	struct cal_block *c;

	mutex_lock(&cal_lock);
	list_for_each_entry(c, &cal_blocks[type], node) {
		list_for_each_entry(b, &c->blobs, node) {
			if (b->info_size < info_size || (match && !match(b, arg)))
				continue;
			if (!mejor || b->orden > mejor->orden)
				mejor = b;
		}
	}
	if (mejor)
		kref_get(&mejor->ref);
	mutex_unlock(&cal_lock);

	return mejor;
}

/**
 * q6cal_get() - la calibración más reciente de un tipo
 * @type: tipo de calibración
 *
 * Se devuelve con q6cal_put(). NULL si la HAL no ha mandado ninguna.
 */
struct q6cal_blob *q6cal_get(enum q6cal_type type)
{
	return type < Q6CAL_TIPOS ? cal_busca(type, 0, NULL, NULL) : NULL;
}
EXPORT_SYMBOL_GPL(q6cal_get);

/* Lo que distingue una calibración de otra; -1 = da igual */
struct cal_clave {
	int path, app_type, acdb_id, rate;
};

static bool cal_igual(int pedido, int dato)
{
	return pedido < 0 || pedido == dato;
}

static bool cal_match_adm_top(const struct q6cal_blob *b, const void *arg)
{
	const struct q6cal_adm_top *i = b->info;
	const struct cal_clave *k = arg;

	return i->topology && i->path == k->path &&
	       cal_igual(k->app_type, i->app_type) &&
	       cal_igual(k->acdb_id, i->acdb_id);
}

static bool cal_match_audproc(const struct q6cal_blob *b, const void *arg)
{
	const struct q6cal_audproc *i = b->info;
	const struct cal_clave *k = arg;

	/* En AUDVOL el cuarto campo es el paso de volumen: se pide con rate -1 */
	return b->size && i->path == k->path &&
	       cal_igual(k->app_type, i->app_type) &&
	       cal_igual(k->acdb_id, i->acdb_id) &&
	       cal_igual(k->rate, i->sample_rate);
}

static bool cal_match_afe_top(const struct q6cal_blob *b, const void *arg)
{
	const struct q6cal_afe_top *i = b->info;
	const struct cal_clave *k = arg;

	return i->topology && i->path == k->path && cal_igual(k->acdb_id, i->acdb_id);
}

static bool cal_match_afe(const struct q6cal_blob *b, const void *arg)
{
	const struct q6cal_afe *i = b->info;
	const struct cal_clave *k = arg;

	return b->size && i->path == k->path && cal_igual(k->acdb_id, i->acdb_id) &&
	       cal_igual(k->rate, i->sample_rate);
}

/**
 * q6cal_adm_topology() - topología del ADM para un sonido
 * @path: Q6CAL_RX o Q6CAL_TX
 * @app_type: tipo de aplicación que dijo la HAL, 0 si no dijo nada
 * @acdb_id: dispositivo que dijo la HAL, 0 si no dijo nada
 *
 * Si la HAL no ha dicho nada, la última que mandó para esa dirección, que es la
 * que prepara justo antes de abrir. En @app_type y @acdb_id deja los de la
 * calibración elegida, para pedir luego sus datos.
 *
 * Return: la topología, o -ENOENT si no hay ninguna que aplicar.
 */
int q6cal_adm_topology(int path, int *app_type, int *acdb_id)
{
	struct cal_clave k = { path, -1, -1, -1 };
	struct q6cal_blob *b = NULL;
	struct q6cal_adm_top *i;
	int topology;

	if (path == Q6CAL_RX ? !READ_ONCE(cal_rx) : !READ_ONCE(cal_tx))
		return -ENOENT;

	if (*acdb_id > 0) {
		k.acdb_id = *acdb_id;
		k.app_type = *app_type;
		b = cal_busca(Q6CAL_ADM_TOPOLOGY, sizeof(*i), cal_match_adm_top, &k);
		k.app_type = -1;
	}
	if (!b)
		b = cal_busca(Q6CAL_ADM_TOPOLOGY, sizeof(*i), cal_match_adm_top, &k);
	if (!b)
		return -ENOENT;

	i = b->info;
	topology = i->topology;
	*app_type = i->app_type;
	*acdb_id = i->acdb_id;
	q6cal_put(b);

	return topology;
}
EXPORT_SYMBOL_GPL(q6cal_adm_topology);

/**
 * q6cal_adm_data() - datos del ADM para la topología elegida
 * @type: Q6CAL_ADM_AUDPROC o Q6CAL_ADM_AUDVOL
 */
struct q6cal_blob *q6cal_adm_data(enum q6cal_type type, int path, int app_type,
				  int acdb_id, int rate)
{
	struct cal_clave k = { path, app_type, acdb_id, rate };
	struct q6cal_blob *b = NULL;

	if (type == Q6CAL_ADM_AUDPROC)
		b = cal_busca(type, sizeof(struct q6cal_audproc), cal_match_audproc, &k);
	if (!b) {
		k.rate = -1;
		b = cal_busca(type, sizeof(struct q6cal_audproc), cal_match_audproc, &k);
	}
	return b;
}
EXPORT_SYMBOL_GPL(q6cal_adm_data);

/* @acdb_id 0: la HAL no lo dijo (una llamada); vale la última de esa dirección */
int q6cal_afe_topology(int path, int acdb_id)
{
	struct cal_clave k = { path, -1, acdb_id > 0 ? acdb_id : -1, -1 };
	struct q6cal_blob *b;
	int topology;

	if (!READ_ONCE(cal_afe))
		return -ENOENT;
	b = cal_busca(Q6CAL_AFE_TOPOLOGY, sizeof(struct q6cal_afe_top),
		      cal_match_afe_top, &k);
	if (!b)
		return -ENOENT;
	topology = ((struct q6cal_afe_top *)b->info)->topology;
	q6cal_put(b);

	return topology;
}
EXPORT_SYMBOL_GPL(q6cal_afe_topology);

struct q6cal_blob *q6cal_afe_data(int path, int acdb_id, int rate)
{
	struct cal_clave k = { path, -1, acdb_id > 0 ? acdb_id : -1, rate };

	if (!READ_ONCE(cal_afe))
		return NULL;
	return cal_busca(path == Q6CAL_RX ? Q6CAL_AFE_COMMON_RX : Q6CAL_AFE_COMMON_TX,
			 sizeof(struct q6cal_afe), cal_match_afe, &k);
}
EXPORT_SYMBOL_GPL(q6cal_afe_data);

/**
 * q6cal_con_instancia() - formato de los parámetros
 *
 * libacdbloader los manda con número de instancia (param_hdr_v3, 16 bytes) o
 * sin él (param_hdr_v1, 12), según la ROM; la orden para el DSP es otra. En el
 * 4.14 lo decía la HAL con un control; aquí se mira en los propios datos.
 *
 * Return: true si todo el bloque encaja con el formato con instancia.
 */
bool q6cal_con_instancia(const struct q6cal_blob *b)
{
	const struct {
		u32 module_id;
		u16 instance_id;
		u16 reserved;
		u32 param_id;
		u32 param_size;
	} __packed *h;
	size_t o = 0;

	while (o < b->size) {
		if (b->size - o < sizeof(*h))
			return false;
		h = b->data + o;
		o += sizeof(*h);
		if (h->reserved || h->param_size > b->size - o)
			return false;
		o += ALIGN(h->param_size, 4);
	}
	return o == b->size;
}
EXPORT_SYMBOL_GPL(q6cal_con_instancia);

static void cal_shm_forget(void *unused)
{
	mutex_lock(&shm_lock);
	shm_va = NULL;
	mutex_unlock(&shm_lock);
}

/**
 * q6cal_shm_init() - reservar la memoria compartida con el ADSP
 * @dev: el dispositivo con la IOMMU del ADSP (q6asm-dai)
 * @sid: su número de flujo, o negativo si va sin IOMMU
 *
 * Dura lo que @dev: al reiniciarse el DSP desaparece y vuelve a nacer con él.
 */
int q6cal_shm_init(struct device *dev, int sid)
{
	dma_addr_t dma;
	void *va = dmam_alloc_coherent(dev, CAL_SHM_TOTAL, &dma,
				       GFP_KERNEL);

	if (!va)
		return -ENOMEM;

	mutex_lock(&shm_lock);
	shm_va = va;
	shm_info.phys = sid < 0 ? dma : dma | (u64)sid << 32;
	shm_info.size = CAL_SHM_SIZE;
	shm_info.gen++;
	mutex_unlock(&shm_lock);

	return devm_add_action_or_reset(dev, cal_shm_forget, NULL);
}
EXPORT_SYMBOL_GPL(q6cal_shm_init);

/**
 * q6cal_shm_begin() - poner una calibración en la memoria compartida
 *
 * Si va bien, nadie más la usa hasta q6cal_shm_end(), que se llama cuando el
 * DSP ya ha contestado.
 */
int q6cal_shm_begin(enum q6cal_shm_svc svc, const struct q6cal_blob *b,
		    struct q6cal_shm *shm)
{
	if (b->size > CAL_SHM_SIZE)
		return -E2BIG;

	mutex_lock(&shm_lock);
	if (!shm_va) {
		mutex_unlock(&shm_lock);
		return -ENODEV;
	}
	memcpy(shm_va + svc * CAL_SHM_SIZE, b->data, b->size);
	dma_wmb();
	*shm = shm_info;
	shm->phys += svc * CAL_SHM_SIZE;

	return 0;
}
EXPORT_SYMBOL_GPL(q6cal_shm_begin);

void q6cal_shm_end(void)
{
	mutex_unlock(&shm_lock);
}
EXPORT_SYMBOL_GPL(q6cal_shm_end);

/**
 * q6cal_voz_topologia() - topología de voz que pide la ROM para esta llamada
 * @path: Q6CAL_RX o Q6CAL_TX
 */
int q6cal_voz_topologia(int path, struct q6cal_voc_top *top)
{
	struct q6cal_blob *b = cal_busca(path == Q6CAL_RX ? Q6CAL_CVP_VOC_RX_TOPOLOGY :
					 Q6CAL_CVP_VOC_TX_TOPOLOGY,
					 offsetof(struct q6cal_voc_top, num_channels),
					 NULL, NULL);

	if (!b)
		return -ENOENT;
	memset(top, 0, sizeof(*top));
	memcpy(top, b->info, min(sizeof(*top), b->info_size));
	q6cal_put(b);

	return top->topology ? 0 : -ENOENT;
}
EXPORT_SYMBOL_GPL(q6cal_voz_topologia);

/**
 * q6cal_voz_memoria() - memoria para los ajustes de una llamada
 * @tabla: dirección de la tabla que describe la zona (struct vss_imemory_table_t)
 * @zona: dirección de la zona, para luego darla de baja o citar un bloque
 * @size: tamaño de la zona
 */
int q6cal_voz_memoria(u64 *tabla, u64 *zona, u32 *size)
{
	__le32 *t;
	int ret = -ENODEV;

	mutex_lock(&shm_lock);
	if (shm_va) {
		*tabla = shm_info.phys + CAL_VOZ_TABLA;
		*zona = shm_info.phys + CAL_VOZ_ZONA;
		*size = CAL_VOZ_SIZE;
		/* Sin tabla siguiente (tres palabras a cero) y un solo bloque */
		t = shm_va + CAL_VOZ_TABLA;
		memset(t, 0, 3 * sizeof(*t));
		t[3] = cpu_to_le32(lower_32_bits(*zona));
		t[4] = cpu_to_le32(upper_32_bits(*zona));
		t[5] = cpu_to_le32(CAL_VOZ_SIZE);
		dma_wmb();
		ret = 0;
	}
	mutex_unlock(&shm_lock);

	return ret;
}
EXPORT_SYMBOL_GPL(q6cal_voz_memoria);

/**
 * q6cal_voz_carga() - copiar un bloque de voz a su hueco
 *
 * Solo con el bloque dado de baja en el DSP: lo lee de ahí mientras está en uso.
 */
int q6cal_voz_carga(enum q6cal_voz_bloque bloque, struct q6cal_voz_dato *d)
{
	static const struct {
		u32 datos, col;
	} tipos[Q6CAL_VOZ_N] = {
		[Q6CAL_VOZ_STREAM]  = { Q6CAL_CVS_VOCSTRM_STATIC, Q6CAL_CVS_VOCSTRM_STATIC_COL },
		[Q6CAL_VOZ_DEVCFG]  = { Q6CAL_CVP_VOCDEV_CFG, Q6CAL_TIPOS },
		[Q6CAL_VOZ_STATIC]  = { Q6CAL_CVP_VOCPROC_STATIC, Q6CAL_CVP_VOCPROC_STATIC_COL },
		[Q6CAL_VOZ_DYNAMIC] = { Q6CAL_CVP_VOCPROC_DYNAMIC, Q6CAL_CVP_VOCPROC_DYNAMIC_COL },
	};
	struct q6cal_blob *b, *c = NULL;
	const struct q6cal_voc_col *col;
	size_t off = CAL_VOZ_ZONA + bloque * CAL_SHM_SIZE;
	int ret = -ENOENT;

	memset(d, 0, sizeof(*d));
	b = q6cal_get(tipos[bloque].datos);
	if (!b || !b->size)
		goto out;
	if (b->size > CAL_SHM_SIZE) {
		ret = -E2BIG;
		goto out;
	}

	if (tipos[bloque].col < Q6CAL_TIPOS) {
		c = cal_busca(tipos[bloque].col, offsetof(struct q6cal_voc_col, column),
			      NULL, NULL);
		if (!c)
			goto out;
		col = c->info;
		/* num_columns y sus columnas, tal cual los mandó la HAL */
		d->col_size = sizeof(u32) +
			      col->num_columns * sizeof(struct q6cal_col);
		if (col->num_columns > ARRAY_SIZE(col->column) ||
		    d->col_size > c->info_size - offsetof(struct q6cal_voc_col, num_columns)) {
			ret = -EINVAL;
			goto out;
		}
		memcpy(d->col, &col->num_columns, d->col_size);
	}
	if (bloque != Q6CAL_VOZ_STREAM && b->info_size >= 2 * sizeof(s32)) {
		d->tx_acdb_id = ((s32 *)b->info)[0];
		d->rx_acdb_id = ((s32 *)b->info)[1];
	}

	mutex_lock(&shm_lock);
	if (shm_va) {
		memcpy(shm_va + off, b->data, b->size);
		dma_wmb();
		d->phys = shm_info.phys + off;
		d->size = b->size;
		ret = 0;
	} else {
		ret = -ENODEV;
	}
	mutex_unlock(&shm_lock);
out:
	q6cal_put(c);
	q6cal_put(b);
	return ret;
}
EXPORT_SYMBOL_GPL(q6cal_voz_carga);

bool q6cal_voz_por_vocoder(void)
{
	return READ_ONCE(cal_por_vocoder);
}
EXPORT_SYMBOL_GPL(q6cal_voz_por_vocoder);

static struct cal_block *cal_find(u32 type, s32 buffer)
{
	struct cal_block *c;

	list_for_each_entry(c, &cal_blocks[type], node)
		if (c->buffer == buffer)
			return c;
	return NULL;
}

static struct cal_block *cal_find_or_add(u32 type, s32 buffer)
{
	struct cal_block *c = cal_find(type, buffer);

	if (c)
		return c;
	if (list_count_nodes(&cal_blocks[type]) >= CAL_MAX_BUFFERS)
		return ERR_PTR(-ENOSPC);
	c = kzalloc(sizeof(*c), GFP_KERNEL);
	if (!c)
		return ERR_PTR(-ENOMEM);
	c->buffer = buffer;
	INIT_LIST_HEAD(&c->blobs);
	list_add_tail(&c->node, &cal_blocks[type]);
	return c;
}

static void cal_drop_blob(struct q6cal_blob *b)
{
	list_del_init(&b->node);
	q6cal_put(b);
}

static void cal_drop(struct cal_block *c)
{
	struct q6cal_blob *b, *n;

	list_del(&c->node);
	if (c->dmabuf)
		dma_buf_put(c->dmabuf);
	list_for_each_entry_safe(b, n, &c->blobs, node)
		cal_drop_blob(b);
	kfree(c);
}

/*
 * libacdbloader reutiliza el mismo bloque para todas las salidas: la del último
 * sonido abierto pisaba la de los demás, y un sonido que se reabría solo (tras
 * quedarse sin datos, por ejemplo) se llevaba la de otro. De los tipos que van
 * por dispositivo se guarda una por dispositivo; de los demás, la última.
 */
static bool cal_por_dispositivo(u32 type)
{
	switch (type) {
	case Q6CAL_ADM_TOPOLOGY:
	case Q6CAL_ADM_AUDPROC:
	case Q6CAL_ADM_AUDVOL:
	case Q6CAL_AFE_COMMON_RX:
	case Q6CAL_AFE_COMMON_TX:
	case Q6CAL_AFE_TOPOLOGY:
		return true;
	default:
		return false;
	}
}

/* Las dos topologías llevan delante el valor, que no distingue al dispositivo */
static bool cal_mismo_dispositivo(const struct q6cal_blob *a, const struct q6cal_blob *b)
{
	size_t o = a->type == Q6CAL_ADM_TOPOLOGY || a->type == Q6CAL_AFE_TOPOLOGY ?
		   sizeof(s32) : 0;

	return a->info_size == b->info_size && a->info_size > o &&
	       !memcmp(a->info + o, b->info + o, a->info_size - o);
}

static void cal_guardar(struct cal_block *c, struct q6cal_blob *nuevo)
{
	struct q6cal_blob *b, *n;
	int cuantos = 0;

	/* En orden de llegada: la primera es la más antigua */
	list_for_each_entry_safe(b, n, &c->blobs, node) {
		if (!cal_por_dispositivo(nuevo->type) || cal_mismo_dispositivo(b, nuevo))
			cal_drop_blob(b);
		else
			cuantos++;
	}
	if (cuantos >= CAL_MAX_BLOBS)
		cal_drop_blob(list_first_entry(&c->blobs, struct q6cal_blob, node));
	list_add_tail(&nuevo->node, &c->blobs);
}

static void cal_drop_type(u32 type, s32 buffer)
{
	struct cal_block *c, *n;

	list_for_each_entry_safe(c, n, &cal_blocks[type], node)
		if (buffer == CAL_ALL_BUFFERS || c->buffer == buffer)
			cal_drop(c);
}

static int cal_allocate(const struct cal_cmd *cmd)
{
	struct dma_buf *dmabuf = NULL;
	struct cal_block *c;

	/* Como en el 4.14: 0 o menos es «sin memoria compartida» */
	if (cmd->mem_handle < 0)
		return -EINVAL;
	if (cmd->mem_handle > 0) {
		dmabuf = dma_buf_get(cmd->mem_handle);
		if (IS_ERR(dmabuf))
			return PTR_ERR(dmabuf);
	}

	c = cal_find_or_add(cmd->cal_type, cmd->buffer_number);
	if (IS_ERR(c)) {
		if (dmabuf)
			dma_buf_put(dmabuf);
		return PTR_ERR(c);
	}
	if (c->dmabuf)
		dma_buf_put(c->dmabuf);
	c->dmabuf = dmabuf;

	return 0;
}

static int cal_copy_data(struct cal_block *c, struct q6cal_blob *b, size_t size)
{
	struct iosys_map map;
	int ret;

	if (size > c->dmabuf->size || size > CAL_MAX_DATA)
		return -EINVAL;

	b->data = kvmalloc(size, GFP_KERNEL);
	if (!b->data)
		return -ENOMEM;

	ret = dma_buf_begin_cpu_access(c->dmabuf, DMA_FROM_DEVICE);
	if (ret)
		return ret;
	ret = dma_buf_vmap_unlocked(c->dmabuf, &map);
	if (!ret) {
		iosys_map_memcpy_from(b->data, &map, 0, size);
		dma_buf_vunmap_unlocked(c->dmabuf, &map);
		b->size = size;
	}
	dma_buf_end_cpu_access(c->dmabuf, DMA_FROM_DEVICE);

	return ret;
}

static int cal_set(const struct cal_cmd *cmd)
{
	size_t info_size = cmd->cal_type_size - CAL_BASIC_SIZE;
	struct q6cal_blob *b;
	struct cal_block *c;
	int ret;

	c = cal_find(cmd->cal_type, cmd->buffer_number);
	if (!c) {
		if (cmd->mem_handle > 0)
			return -EINVAL;
		c = cal_find_or_add(cmd->cal_type, cmd->buffer_number);
		if (IS_ERR(c))
			return PTR_ERR(c);
	}

	b = kzalloc(sizeof(*b), GFP_KERNEL);
	if (!b)
		return -ENOMEM;
	kref_init(&b->ref);
	INIT_LIST_HEAD(&b->node);
	b->type = cmd->cal_type;
	b->buffer = cmd->buffer_number;

	if (info_size) {
		b->info = kmemdup(cmd->info, info_size, GFP_KERNEL);
		if (!b->info) {
			ret = -ENOMEM;
			goto err;
		}
		b->info_size = info_size;
	}
	/* cal_size 0: el tipo no trae datos o la ACDB no los tiene para ese caso */
	if (cmd->cal_size < 0) {
		ret = -EINVAL;
		goto err;
	}
	if (cmd->cal_size && c->dmabuf) {
		ret = cal_copy_data(c, b, cmd->cal_size);
		if (ret)
			goto err;
	}

	b->orden = ++cal_orden;
	cal_guardar(c, b);

	return 0;
err:
	q6cal_put(b);
	return ret;
}

static long cal_ioctl(struct file *f, unsigned int nr, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;
	unsigned int cmd = _IOC_NR(nr);
	struct cal_cmd *d;
	s32 size;
	int ret = 0;

	/* El tamaño codificado es el de un puntero: 4 en la HAL de 32 bits, 8 en la de 64 */
	if (_IOC_TYPE(nr) != CAL_MAGIC || cmd < CAL_ALLOCATE || cmd > CAL_POST)
		return -EFAULT;
	if (get_user(size, (s32 __user *)uarg))
		return -EFAULT;
	if (size < (s32)sizeof(*d) || size > CAL_MAX_CMD)
		return -EINVAL;

	d = memdup_user(uarg, size);
	if (IS_ERR(d))
		return PTR_ERR(d);

	if (d->cal_type < 0 || d->cal_type >= Q6CAL_TIPOS ||
	    d->cal_type_size < (s32)CAL_BASIC_SIZE ||
	    d->cal_type_size > size - (s32)CAL_HDR_SIZE ||
	    d->buffer_number < 0) {
		ret = -EINVAL;
		goto out;
	}

	mutex_lock(&cal_lock);
	switch (cmd) {
	case CAL_ALLOCATE:
		if (d->cal_type <= Q6CAL_CVS_VOCSTRM_STATIC_COL)
			WRITE_ONCE(cal_por_vocoder, !!(d->type_version & 0x10000));
		ret = cal_allocate(d);
		break;
	case CAL_DEALLOCATE:
		cal_drop_type(d->cal_type, d->buffer_number);
		break;
	case CAL_SET:
		ret = cal_set(d);
		break;
	default:
		/*
		 * PREPARE y POST: en el 4.14 ningún tipo del sweet hace nada con
		 * ellas. GET: solo la protección de altavoz con WSA; se devuelve
		 * lo recibido, como hacía sin nadie que la atendiera.
		 */
		break;
	}
	mutex_unlock(&cal_lock);

	if (cal_log || ret)
		pr_info("q6cal: %s: orden %u %s[%d] %d bytes, info %zu: %d\n",
			current->comm, cmd, cal_nombres[d->cal_type],
			d->buffer_number, d->cal_size,
			d->cal_type_size - CAL_BASIC_SIZE, ret);

	if (!ret && cmd == CAL_GET &&
	    copy_to_user(uarg, d, CAL_HDR_SIZE + d->cal_type_size))
		ret = -EFAULT;
out:
	kfree(d);
	return ret;
}

static int cal_open(struct inode *inode, struct file *f)
{
	mutex_lock(&cal_lock);
	cal_users++;
	mutex_unlock(&cal_lock);
	return 0;
}

static int cal_release(struct inode *inode, struct file *f)
{
	int i;

	mutex_lock(&cal_lock);
	if (!--cal_users)
		for (i = 0; i < Q6CAL_TIPOS; i++)
			cal_drop_type(i, CAL_ALL_BUFFERS);
	mutex_unlock(&cal_lock);
	return 0;
}

static const struct file_operations cal_fops = {
	.owner		= THIS_MODULE,
	.open		= cal_open,
	.release	= cal_release,
	.unlocked_ioctl	= cal_ioctl,
	.compat_ioctl	= compat_ptr_ioctl,
};

static struct miscdevice cal_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "msm_audio_cal",
	.fops	= &cal_fops,
};

/* /sys/kernel/debug/q6cal: qué ha mandado la HAL (sin volcar los datos) */
static int cal_lista_show(struct seq_file *s, void *unused)
{
	struct q6cal_blob *b;
	struct cal_block *c;
	size_t i;
	u32 w;
	int t;

	mutex_lock(&cal_lock);
	for (t = 0; t < Q6CAL_TIPOS; t++) {
		list_for_each_entry(c, &cal_blocks[t], node) {
			list_for_each_entry(b, &c->blobs, node) {
				seq_printf(s, "%-26s [%d] orden %llu, %zu bytes, crc %08x, info",
					   cal_nombres[t], c->buffer, b->orden, b->size,
					   b->size ? crc32(0, b->data, b->size) : 0);
				for (i = 0; i + 4 <= min_t(size_t, b->info_size, 24); i += 4) {
					memcpy(&w, b->info + i, 4);
					seq_printf(s, w > 0xffff ? " 0x%x" : " %u", w);
				}
				seq_putc(s, '\n');
			}
		}
	}
	mutex_unlock(&cal_lock);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(cal_lista);

static int __init q6cal_init(void)
{
	int i;

	for (i = 0; i < Q6CAL_TIPOS; i++)
		INIT_LIST_HEAD(&cal_blocks[i]);
	debugfs_create_file("q6cal", 0440, NULL, NULL, &cal_lista_fops);

	return misc_register(&cal_misc);
}
device_initcall(q6cal_init);

MODULE_DESCRIPTION("sweet: calibración de audio ACDB de la HAL de Qualcomm");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("DMA_BUF");
