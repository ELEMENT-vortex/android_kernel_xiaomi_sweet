// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2012-2017, The Linux Foundation. All rights reserved.
// Copyright (c) 2020, Stephan Gerhold

#include <linux/device.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/soc/qcom/apr.h>
#include "q6afe.h"
#include "q6cal.h"
#include "q6core.h"
#include "q6cvp.h"
#include "q6cvs.h"
#include "q6mvm.h"
#include "q6voice-common.h"

#define VSS_IVOCPROC_TOPOLOGY_ID_NONE			0x00010F70
#define VSS_IVOCPROC_TOPOLOGY_ID_TX_SM_ECNS		0x00010F71
#define VSS_IVOCPROC_TOPOLOGY_ID_RX_DEFAULT		0x00010F77

/*
 * Qué se aplica de la calibración de la ROM (ACDB) a las llamadas.
 * sweet (revisión 20/12): apagado por defecto hasta probarlo. Encendido, el
 * DSP aplica el paso de volumen y vx_audio618 también atenúa los AW (volumen
 * doble), y el micro de subida va a dos canales con uno solo cableado.
 */
static bool cal_voz;
module_param_named(cal, cal_voz, bool, 0644);
MODULE_PARM_DESC(cal, "Usar la calibración de la ROM en la siguiente llamada");

/* Para vx_audio618: si es N, el volumen de llamada lo pone él en el amplificador */
static bool vol_dsp;
module_param(vol_dsp, bool, 0444);
MODULE_PARM_DESC(vol_dsp, "El DSP aplica los pasos de volumen de la llamada");

struct q6voice_path_runtime {
	struct q6voice_session *sessions[Q6VOICE_SERVICE_COUNT];
	unsigned int started;
	/* sweet: calibración de la ROM */
	bool cal;		/* esta llamada la usa */
	bool pausada;		/* cambiando de dispositivo */
	u32 mem_handle;		/* zona de q6cal mapeada por el MVM */
	u64 mem_zona;
	unsigned long altas;	/* bloques dados de alta (enum q6cal_voz_bloque) */
	u32 topo[2];		/* módulos precargados: Q6CAL_RX y Q6CAL_TX */
};

struct q6voice_path {
	struct q6voice *v;

	enum q6voice_path_type type;
	int tx_port, rx_port;
	u32 tx_topo, rx_topo;
	/* Serialize access to voice path session */
	struct mutex lock;
	struct q6voice_path_runtime *runtime;
};

struct q6voice {
	struct device *dev;
	bool cvd_v2_3;
	bool cvd_detected;
	struct q6voice_path paths[Q6VOICE_PATH_COUNT];
	/* "Voice Tx Mute", "Voice Rx Gain", ...: shared by all sessions */
	u32 vol_val[Q6VOICE_VOL_CTL_COUNT];
	u16 vol_ramp[Q6VOICE_VOL_CTL_COUNT];
};

/*
 * CVD 2.3 and newer (SDM670, SM6150/SM7150, ...) want a different vocproc
 * set-up sequence. Downstream decides this from the CVP service's API version
 * as reported by AVCS: version 2 or newer gets the v3 create command plus the
 * endpoint format and a topology commit. "qcom,cvd-v2.3" in the DT still
 * forces it, for firmware that does not answer the version query.
 */
#define Q6VOICE_CVP_VERSION_2	2

static void q6voice_detect_cvd(struct q6voice *v)
{
	struct q6core_svc_api_info info = { };
	int ret;

	if (v->cvd_detected)
		return;
	v->cvd_detected = true;

	ret = q6core_get_svc_api_info(APR_SVC_ADSP_CVP, &info);
	if (ret) {
		dev_warn(v->dev, "could not read the CVP API version (%d), using the pre-2.3 sequence\n",
			 ret);
		return;
	}

	v->cvd_v2_3 = info.api_version >= Q6VOICE_CVP_VERSION_2;
	dev_info(v->dev, "CVP API version %u.%u: %s vocproc set-up\n",
		 info.api_version, info.api_branch_version,
		 v->cvd_v2_3 ? "CVD 2.3" : "legacy");
}

/*
 * CVD 2.3 does not take the endpoint format from the AFE port: it has to be
 * told, and the topology committed, before the vocproc can be enabled
 * (downstream: voice_send_cvp_create_cmd() followed by
 * voice_send_cvp_channel_info_cmd/media_format_cmd/topology_commit).
 */
static int q6voice_send_formats(struct device *dev, struct q6voice_session *cvp,
				const struct q6voice_fmt *rx,
				const struct q6voice_fmt *tx, bool cal)
{
	int ret;

	ret = q6cvp_send_channel_info(cvp, Q6CVP_RX, rx);
	if (ret) {
		dev_err(dev, "failed to set cvp rx channel info: %d\n", ret);
		return ret;
	}

	ret = q6cvp_send_channel_info(cvp, Q6CVP_TX, tx);
	if (ret) {
		dev_err(dev, "failed to set cvp tx channel info: %d\n", ret);
		return ret;
	}

	if (cal) {
		ret = q6cvp_send_channel_info(cvp, Q6CVP_EC, rx);
		if (ret)
			dev_warn(dev, "sin canales de la referencia de eco: %d\n", ret);
	}

	ret = q6cvp_send_media_format(cvp, Q6CVP_RX, rx);
	if (ret) {
		dev_err(dev, "failed to set cvp rx media format: %d\n", ret);
		return ret;
	}

	ret = q6cvp_send_media_format(cvp, Q6CVP_TX, tx);
	if (ret) {
		dev_err(dev, "failed to set cvp tx media format: %d\n", ret);
		return ret;
	}

	ret = q6cvp_topology_commit(cvp);
	if (ret) {
		dev_err(dev, "failed to commit cvp topology: %d\n", ret);
		return ret;
	}

	if (cal) {
		ret = q6cvp_send_mfc(cvp, rx);
		if (ret)
			dev_warn(dev, "sin reparto a dos canales: %d\n", ret);
	}

	return 0;
}

/*
 * sweet: calibración de la ROM para las llamadas, como voice_setup_vocproc()
 * del 4.14. La HAL manda las topologías (con sus canales: la de subida usa los
 * dos micrófonos) y cuatro bloques de ajustes. El DSP los lee de la memoria
 * compartida mientras dura la llamada, así que se mapean al empezar y se dan de
 * baja antes de tocarlos.
 *
 * La topología de subida sin sus ajustes manda silencio: si algo falla, la
 * llamada se monta entera sin calibración, que es como iba antes.
 */
static const struct {
	const char *nombre;
	enum q6voice_service_type svc;
	u32 alta[2], baja[2];	/* [1]: calibración por códec de voz */
} q6voice_bloques[Q6CAL_VOZ_N] = {
	[Q6CAL_VOZ_STREAM] = { "red", Q6VOICE_SERVICE_CVS,
		{ 0x00011369, 0x0001307D }, { 0x0001127A, 0x0001307E } },
	[Q6CAL_VOZ_DEVCFG] = { "dispositivo", Q6VOICE_SERVICE_CVP,
		{ 0x00011371, 0x00011371 }, { 0x00011372, 0x00011372 } },
	[Q6CAL_VOZ_STATIC] = { "eco y ruido", Q6VOICE_SERVICE_CVP,
		{ 0x00011373, 0x00013079 }, { 0x00011276, 0x0001307A } },
	[Q6CAL_VOZ_DYNAMIC] = { "volumen", Q6VOICE_SERVICE_CVP,
		{ 0x00011374, 0x0001307B }, { 0x00011375, 0x0001307C } },
};

static int q6voice_cal_alta(struct q6voice_path *p, enum q6cal_voz_bloque b)
{
	struct q6voice_path_runtime *r = p->runtime;
	struct device *dev = p->v->dev;
	struct q6cal_voz_dato *d;
	int ret;

	d = kmalloc_obj(*d, GFP_KERNEL);
	if (!d)
		return -ENOMEM;

	ret = q6cal_voz_carga(b, d);
	if (!ret)
		ret = q6voice_common_register_cal(r->sessions[q6voice_bloques[b].svc],
						  q6voice_bloques[b].alta[q6cal_voz_por_vocoder()],
						  r->mem_handle, d->phys, d->size,
						  d->col, d->col_size);
	if (!ret)
		__set_bit(b, &r->altas);
	dev_info(dev, "ajustes de %s: micro %d, salida %d, %u bytes: %d\n",
		 q6voice_bloques[b].nombre, d->tx_acdb_id, d->rx_acdb_id, d->size, ret);
	kfree(d);

	return ret;
}

/* @todos: también los del stream, que no cambian con el dispositivo */
static void q6voice_cal_bajas(struct q6voice_path *p, bool todos)
{
	struct q6voice_path_runtime *r = p->runtime;
	int b, ret;

	for (b = Q6CAL_VOZ_N - 1; b >= 0; b--) {
		if (b == Q6CAL_VOZ_STREAM && !todos)
			continue;
		if (!__test_and_clear_bit(b, &r->altas))
			continue;
		ret = q6voice_common_cmd(r->sessions[q6voice_bloques[b].svc],
					 q6voice_bloques[b].baja[q6cal_voz_por_vocoder()]);
		if (ret)
			dev_warn(p->v->dev, "baja de los ajustes de %s: %d\n",
				 q6voice_bloques[b].nombre, ret);
	}
	vol_dsp = false;
}

static void q6voice_cal_modulos(struct q6voice_path *p, u32 rx, u32 tx)
{
	u32 nueva[2] = { rx, tx };
	int i;

	for (i = 0; i < 2; i++) {
		u32 vieja = p->runtime->topo[i];

		if (vieja == nueva[i])
			continue;
		if (nueva[i])
			q6core_topo_modules(nueva[i], true);
		if (vieja)
			q6core_topo_modules(vieja, false);
		p->runtime->topo[i] = nueva[i];
	}
}

/* Topologías y formatos de los dos extremos según la ROM */
static int q6voice_cal_formatos(struct q6voice_path *p, struct q6voice_fmt *rx,
				struct q6voice_fmt *tx, u32 *rx_topo, u32 *tx_topo)
{
	struct q6voice_fmt *f[2] = { rx, tx };
	u32 *topo[2] = { rx_topo, tx_topo };
	int port[2] = { p->rx_port, p->tx_port };
	struct q6cal_voc_top top;
	int i, ret, rate, bits;

	for (i = 0; i < 2; i++) {
		ret = q6cal_voz_topologia(i, &top);
		if (ret)
			return ret;
		*topo[i] = top.topology;

		q6cvp_default_fmt(f[i], q6afe_get_port_id(port[i]), i == Q6CAL_TX);
		if (top.num_channels && top.num_channels <= Q6VOICE_FMT_CANALES) {
			f[i]->ch = top.num_channels;
			memcpy(f[i]->map, top.channel_mapping, sizeof(f[i]->map));
		}
		if (!q6afe_port_format(port[i], &rate, &bits)) {
			f[i]->rate = rate;
			f[i]->bits = bits;
		}
	}

	return 0;
}

/* Bloques del vocproc; el de eco y ruido es el único imprescindible */
static int q6voice_cal_vocproc(struct q6voice_path *p)
{
	int ret;

	q6voice_cal_alta(p, Q6CAL_VOZ_DEVCFG);
	ret = q6voice_cal_alta(p, Q6CAL_VOZ_STATIC);
	if (ret)
		return ret;
	q6voice_cal_alta(p, Q6CAL_VOZ_DYNAMIC);

	return 0;
}

static bool q6voice_cal_empieza(struct q6voice_path *p)
{
	struct q6voice_path_runtime *r = p->runtime;
	struct q6cal_voc_top top;
	u64 tabla;
	u32 size;
	int ret;

	if (!READ_ONCE(cal_voz) || !p->v->cvd_v2_3 ||
	    q6cal_voz_topologia(Q6CAL_RX, &top) || q6cal_voz_topologia(Q6CAL_TX, &top))
		return false;

	ret = q6core_register_topologies();
	if (!ret)
		ret = q6cal_voz_memoria(&tabla, &r->mem_zona, &size);
	if (!ret)
		ret = q6mvm_map(r->sessions[Q6VOICE_SERVICE_MVM], tabla, &r->mem_handle);
	if (ret)
		dev_warn(p->v->dev, "llamada sin calibración de la ROM: %d\n", ret);

	return !ret;
}

static void q6voice_cal_termina(struct q6voice_path *p)
{
	struct q6voice_path_runtime *r = p->runtime;
	int ret;

	if (!r->mem_handle)
		return;
	ret = q6mvm_unmap(r->sessions[Q6VOICE_SERVICE_MVM], r->mem_handle);
	if (ret)
		dev_warn(p->v->dev, "memoria de los ajustes sin soltar: %d\n", ret);
	r->mem_handle = 0;
	r->cal = false;
}

static int q6voice_send_vol_ctl(struct q6voice_path *p, enum q6voice_vol_ctl ctl)
{
	struct q6voice *v = p->v;
	struct q6voice_session *cvp = p->runtime->sessions[Q6VOICE_SERVICE_CVP];
	struct q6voice_session *cvs = p->runtime->sessions[Q6VOICE_SERVICE_CVS];
	u32 val = v->vol_val[ctl];
	u16 ramp = v->vol_ramp[ctl];

	/* Sin vocproc (p. ej. falló rehacer la llamada tras cambiar de
	 * dispositivo) no hay a quién mandarlo: evita un NULL en
	 * q6voice_common_send() (revisión 20/12). */
	if (ctl != Q6VOICE_TX_MUTE && !cvp)
		return -ENODEV;

	switch (ctl) {
	case Q6VOICE_TX_MUTE:
		if (!cvs) {
			cvs = q6cvs_session_create(p->type);
			if (IS_ERR(cvs))
				return PTR_ERR(cvs);
			p->runtime->sessions[Q6VOICE_SERVICE_CVS] = cvs;
		}
		return q6voice_common_set_mute(cvs, true, val, ramp);
	case Q6VOICE_TX_DEV_MUTE:
		return q6voice_common_set_mute(cvp, true, val, ramp);
	case Q6VOICE_RX_DEV_MUTE:
		return q6voice_common_set_mute(cvp, false, val, ramp);
	case Q6VOICE_RX_GAIN: {
		int ret;

		/* Los pasos son filas de la tabla de volumen: sin ella, los rechaza */
		if (!test_bit(Q6CAL_VOZ_DYNAMIC, &p->runtime->altas))
			return -ENODATA;
		ret = q6voice_common_set_rx_step(cvp, val, ramp);
		vol_dsp = !ret;
		return ret;
	}
	default:
		return -EINVAL;
	}
}

static const char * const q6voice_vol_ctl_name[] = {
	[Q6VOICE_TX_MUTE]	= "stream tx mute",
	[Q6VOICE_TX_DEV_MUTE]	= "vocproc tx mute",
	[Q6VOICE_RX_DEV_MUTE]	= "vocproc rx mute",
	[Q6VOICE_RX_GAIN]	= "vocproc rx volume step",
};

/*
 * Downstream sends the TX mute state of the vocproc (device) and of the
 * stream at every call start, plus the RX volume step; do the same rather
 * than rely on the DSP's defaults. Without the TX unmute the uplink of a
 * modem call stayed silent on SM7150 (CVD 2.3). A failure is logged, not
 * fatal: the downlink works either way.
 */
static void q6voice_send_vol_ctls(struct q6voice_path *p)
{
	enum q6voice_vol_ctl ctl;
	int ret;

	for (ctl = 0; ctl < Q6VOICE_VOL_CTL_COUNT; ctl++) {
		/* RX not muted and the DSP's default volume: nothing to send */
		if (ctl == Q6VOICE_RX_DEV_MUTE && !p->v->vol_val[ctl])
			continue;
		ret = q6voice_send_vol_ctl(p, ctl);
		dev_info(p->v->dev, "%s %u: %d\n", q6voice_vol_ctl_name[ctl],
			 p->v->vol_val[ctl], ret);
	}
}

int q6voice_set_vol_ctl(struct q6voice *v, enum q6voice_vol_ctl ctl,
			u32 value, u16 ramp_ms)
{
	enum q6voice_path_type path;
	int ret = 0;

	if (ctl >= Q6VOICE_VOL_CTL_COUNT)
		return -EINVAL;

	for (path = 0; path < Q6VOICE_PATH_COUNT; ++path) {
		struct q6voice_path *p = &v->paths[path];
		int err;

		mutex_lock(&p->lock);
		v->vol_val[ctl] = value;
		v->vol_ramp[ctl] = ramp_ms;
		if (p->runtime && p->runtime->started == 3) {
			err = q6voice_send_vol_ctl(p, ctl);
			dev_info(v->dev, "path %d: %s %u: %d\n", path,
				 q6voice_vol_ctl_name[ctl], value, err);
			if (err)
				ret = err;
		}
		mutex_unlock(&p->lock);
	}

	return ret;
}
EXPORT_SYMBOL_GPL(q6voice_set_vol_ctl);

u32 q6voice_get_vol_ctl(struct q6voice *v, enum q6voice_vol_ctl ctl)
{
	return ctl < Q6VOICE_VOL_CTL_COUNT ? v->vol_val[ctl] : 0;
}
EXPORT_SYMBOL_GPL(q6voice_get_vol_ctl);

static void q6voice_release_cvp(struct q6voice_path *p)
{
	struct q6voice_session *cvp = p->runtime->sessions[Q6VOICE_SERVICE_CVP];

	if (cvp) {
		p->runtime->sessions[Q6VOICE_SERVICE_CVP] = NULL;
		q6voice_session_release(cvp);
	}
}

/* Crear el vocproc, conectarlo y arrancar la voz; si falla, no deja nada */
static int q6voice_path_setup(struct q6voice_path *p)
{
	struct q6voice_path_runtime *r = p->runtime;
	struct q6voice_session *mvm = r->sessions[Q6VOICE_SERVICE_MVM];
	struct device *dev = p->v->dev;
	u16 tx_port = q6afe_get_port_id(p->tx_port);
	u16 rx_port = q6afe_get_port_id(p->rx_port);
	u32 tx_topo = p->tx_topo, rx_topo = p->rx_topo;
	struct q6voice_session *cvp, *cvs;
	struct q6voice_fmt rx, tx;
	int ret;

	q6cvp_default_fmt(&rx, rx_port, false);
	q6cvp_default_fmt(&tx, tx_port, true);
	if (r->cal) {
		ret = q6voice_cal_formatos(p, &rx, &tx, &rx_topo, &tx_topo);
		if (ret)
			return ret;
		q6voice_cal_modulos(p, rx_topo, tx_topo);
		dev_info(dev, "topologías de la ROM: salida 0x%x (%u can., %u Hz, %u bits), micro 0x%x (%u can., %u Hz, %u bits)\n",
			 rx_topo, rx.ch, rx.rate, rx.bits, tx_topo, tx.ch, tx.rate, tx.bits);
	}

	if (p->v->cvd_v2_3)
		cvp = q6cvp_session_create_v3(p->type, tx_port, rx_port, tx_topo, rx_topo);
	else
		cvp = q6cvp_session_create(p->type, tx_port, rx_port, tx_topo, rx_topo);
	if (IS_ERR(cvp)) {
		dev_err(dev, "failed to create cvp session (tx port %#x, rx port %#x): %ld\n",
			tx_port, rx_port, PTR_ERR(cvp));
		return PTR_ERR(cvp);
	}
	r->sessions[Q6VOICE_SERVICE_CVP] = cvp;

	if (p->v->cvd_v2_3) {
		ret = q6voice_send_formats(dev, cvp, &rx, &tx, r->cal);
		if (ret)
			goto cvp_err;
	}

	if (r->cal) {
		cvs = r->sessions[Q6VOICE_SERVICE_CVS];
		if (!cvs) {
			cvs = q6cvs_session_create(p->type);
			if (!IS_ERR(cvs))
				r->sessions[Q6VOICE_SERVICE_CVS] = cvs;
		}
		if (r->sessions[Q6VOICE_SERVICE_CVS])
			q6voice_cal_alta(p, Q6CAL_VOZ_STREAM);
		ret = q6voice_cal_vocproc(p);
		if (ret)
			goto cal_err;
	}

	ret = q6cvp_enable(cvp, true);
	if (ret) {
		dev_err(dev, "failed to enable cvp: %d\n", ret);
		goto cal_err;
	}

	ret = q6mvm_attach(mvm, cvp, true);
	if (ret) {
		dev_err(dev, "failed to attach cvp to mvm: %d\n", ret);
		goto enable_err;
	}

	/* Antes de empezar, para que no suene un instante a todo volumen */
	if (r->cal)
		q6voice_send_vol_ctl(p, Q6VOICE_RX_GAIN);

	ret = q6mvm_start(mvm, true);
	if (ret) {
		dev_err(dev, "failed to start voice: %d\n", ret);
		goto start_err;
	}

	q6voice_send_vol_ctls(p);
	return 0;

start_err:
	q6mvm_start(mvm, false);
	q6mvm_attach(mvm, cvp, false);
enable_err:
	q6cvp_enable(cvp, false);
cal_err:
	q6voice_cal_bajas(p, true);
cvp_err:
	q6voice_release_cvp(p);
	return ret;
}

static int q6voice_path_start(struct q6voice_path *p)
{
	struct q6voice_path_runtime *r = p->runtime;
	struct device *dev = p->v->dev;
	struct q6voice_session *mvm;
	int ret;

	dev_dbg(dev, "start path %d\n", p->type);

	mvm = r->sessions[Q6VOICE_SERVICE_MVM];
	if (!mvm) {
		mvm = q6mvm_session_create(p->type);
		if (IS_ERR(mvm)) {
			dev_err(dev, "failed to create mvm session: %ld\n",
				PTR_ERR(mvm));
			return PTR_ERR(mvm);
		}
		r->sessions[Q6VOICE_SERVICE_MVM] = mvm;
	}

	q6voice_detect_cvd(p->v);
	r->pausada = false;
	r->cal = q6voice_cal_empieza(p);

	ret = q6voice_path_setup(p);
	if (ret && r->cal) {
		dev_warn(dev, "la calibración de la ROM falla (%d): llamada sin ella\n", ret);
		q6voice_cal_termina(p);
		ret = q6voice_path_setup(p);
	}
	if (ret)
		q6voice_cal_termina(p);

	return ret;
}

int q6voice_start(struct q6voice *v, enum q6voice_path_type path, bool capture)
{
	struct q6voice_path *p = &v->paths[path];
	int ret = 0;

	mutex_lock(&p->lock);
	if (!p->runtime) {
		p->runtime = kzalloc_obj(*p->runtime, GFP_KERNEL);
		if (!p->runtime) {
			ret = -ENOMEM;
			goto out;
		}
	}

	if (p->runtime->started & BIT(capture)) {
		ret = -EALREADY;
		goto out;
	}

	p->runtime->started |= BIT(capture);

	/* FIXME: For now we only start if both RX/TX are active */
	if (p->runtime->started != 3)
		goto out;

	ret = q6voice_path_start(p);
	if (ret) {
		p->runtime->started &= ~BIT(capture);
		dev_err(v->dev, "failed to start path %d: %d\n", path, ret);
		goto out;
	}

out:
	mutex_unlock(&p->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(q6voice_start);

static void q6voice_path_stop(struct q6voice_path *p)
{
	struct device *dev = p->v->dev;
	struct q6voice_session *mvm = p->runtime->sessions[Q6VOICE_SERVICE_MVM];
	struct q6voice_session *cvp = p->runtime->sessions[Q6VOICE_SERVICE_CVP];
	int ret;

	dev_dbg(dev, "stop path %d\n", p->type);

	if (!cvp)
		return;

	ret = q6mvm_start(mvm, false);
	if (ret)
		dev_err(dev, "failed to stop voice: %d\n", ret);

	ret = q6mvm_attach(mvm, cvp, false);
	if (ret)
		dev_err(dev, "failed to detach cvp from mvm: %d\n", ret);

	ret = q6cvp_enable(cvp, false);
	if (ret)
		dev_err(dev, "failed to disable cvp: %d\n", ret);

	q6voice_cal_bajas(p, true);
	q6voice_cal_modulos(p, 0, 0);
	q6voice_release_cvp(p);
	q6voice_cal_termina(p);
	p->runtime->pausada = false;
}

/*
 * sweet: la HAL cambia de auricular a altavoz con la llamada en marcha: quita
 * la ruta, manda la calibración del dispositivo nuevo y pone la ruta. Como
 * voc_disable_device() y voc_enable_device() del 4.14, pero solo si la llamada
 * lleva calibración; sin ella el vocproc sigue igual, como hasta ahora.
 */
static int q6voice_path_cambia(struct q6voice_path *p)
{
	struct q6voice_path_runtime *r = p->runtime;
	struct q6voice_session *cvp = r->sessions[Q6VOICE_SERVICE_CVP];
	struct device *dev = p->v->dev;
	struct q6voice_fmt rx, tx;
	u32 rx_topo, tx_topo;
	int ret;

	ret = q6voice_cal_formatos(p, &rx, &tx, &rx_topo, &tx_topo);
	if (ret)
		return ret;
	q6voice_cal_modulos(p, rx_topo, tx_topo);

	ret = q6cvp_set_device(cvp, tx.port_id, rx.port_id, tx_topo, rx_topo);
	if (ret)
		return ret;
	ret = q6voice_send_formats(dev, cvp, &rx, &tx, true);
	if (ret)
		return ret;
	ret = q6voice_cal_vocproc(p);
	if (ret)
		return ret;
	ret = q6mvm_start(r->sessions[Q6VOICE_SERVICE_MVM], true);
	if (ret)
		return ret;

	dev_info(dev, "cambio de dispositivo: salida 0x%x, micro 0x%x\n", rx_topo, tx_topo);
	q6voice_send_vol_ctls(p);
	return 0;
}

/**
 * q6voice_route() - la HAL pone o quita la ruta de un sentido de la llamada
 * @on: al quitarla, se llama antes; al ponerla, con el puerto ya en marcha
 */
void q6voice_route(struct q6voice *v, enum q6voice_path_type path, bool on)
{
	struct q6voice_path *p = &v->paths[path];
	struct q6voice_path_runtime *r;
	int ret;

	mutex_lock(&p->lock);
	r = p->runtime;
	if (!r || r->started != 3 || !r->cal || !r->sessions[Q6VOICE_SERVICE_CVP])
		goto out;

	if (!on && !r->pausada) {
		ret = q6mvm_pause(r->sessions[Q6VOICE_SERVICE_MVM]);
		if (ret)
			dev_warn(v->dev, "la voz no se pausa: %d\n", ret);
		q6voice_cal_bajas(p, false);
		r->pausada = true;
	} else if (on && r->pausada && p->tx_port && p->rx_port) {
		ret = q6voice_path_cambia(p);
		r->pausada = false;
		if (ret) {
			dev_warn(v->dev, "cambio de dispositivo: %d; se rehace la llamada\n", ret);
			q6voice_path_stop(p);
			ret = q6voice_path_start(p);
			if (ret)
				dev_err(v->dev, "llamada sin voz: %d\n", ret);
		}
	}
out:
	mutex_unlock(&p->lock);
}
EXPORT_SYMBOL_GPL(q6voice_route);

static void q6voice_path_destroy(struct q6voice_path *p)
{
	struct q6voice_path_runtime *runtime = p->runtime;
	enum q6voice_service_type svc;

	for (svc = 0; svc < Q6VOICE_SERVICE_COUNT; ++svc) {
		if (runtime->sessions[svc])
			q6voice_session_release(runtime->sessions[svc]);
	}

	p->runtime = NULL;
	kfree(runtime);
}

int q6voice_stop(struct q6voice *v, enum q6voice_path_type path, bool capture)
{
	struct q6voice_path *p = &v->paths[path];
	int ret = 0;

	mutex_lock(&p->lock);
	if (!p->runtime || !(p->runtime->started & BIT(capture)))
		goto out;

	if (p->runtime->started == 3)
		q6voice_path_stop(p);

	p->runtime->started &= ~BIT(capture);

	if (p->runtime->started == 0)
		q6voice_path_destroy(p);

out:
	mutex_unlock(&p->lock);
	return ret;
}
EXPORT_SYMBOL_GPL(q6voice_stop);

static void q6voice_free(void *data)
{
	struct q6voice *v = data;
	enum q6voice_path_type path;

	for (path = 0; path < Q6VOICE_PATH_COUNT; ++path) {
		struct q6voice_path *p = &v->paths[path];

		mutex_lock(&p->lock);
		if (p->runtime) {
			dev_warn(v->dev,
				 "q6voice_remove() called while path %d is active\n",
				 path);

			if (p->runtime->started == 3)
				q6voice_path_stop(p);
			q6voice_path_destroy(p);
		}
		mutex_unlock(&p->lock);
		mutex_destroy(&p->lock);
	}
}

struct q6voice *q6voice_create(struct device *dev, bool cvd_v2_3)
{
	struct q6voice *v;
	enum q6voice_path_type path;
	int ret;

	v = devm_kzalloc(dev, sizeof(*v), GFP_KERNEL);
	if (!v)
		return ERR_PTR(-ENOMEM);

	v->dev = dev;
	v->cvd_v2_3 = cvd_v2_3;
	/* a forced CVD 2.3 sequence needs no detection */
	v->cvd_detected = cvd_v2_3;

	for (path = 0; path < Q6VOICE_PATH_COUNT; ++path) {
		struct q6voice_path *p = &v->paths[path];

		p->v = v;
		p->type = path;
		/*
		 * sweet sweet: sin procesado (0x10F70). La supresión de eco/ruido
		 * de un micro (0x10F71) envía silencio sin la calibración (ACDB) de
		 * Xiaomi: en llamada real el otro lado no oía nada. Igual en surya
		 * (linux-phone-oco/surya-lab, ucm VoiceCall.conf).
		 */
		p->tx_topo = VSS_IVOCPROC_TOPOLOGY_ID_NONE;
		p->rx_topo = VSS_IVOCPROC_TOPOLOGY_ID_RX_DEFAULT;
		mutex_init(&p->lock);
	}

	ret = devm_add_action(dev, q6voice_free, v);
	if (ret)
		return ERR_PTR(ret);

	return v;
}
EXPORT_SYMBOL_GPL(q6voice_create);

int q6voice_get_port(struct q6voice *v, enum q6voice_path_type path,
		     bool capture)
{
	struct q6voice_path *p = &v->paths[path];

	if (capture)
		return p->tx_port;
	else
		return p->rx_port;
}
EXPORT_SYMBOL_GPL(q6voice_get_port);

void q6voice_set_port(struct q6voice *v, enum q6voice_path_type path,
		      bool capture, int index)
{
	struct q6voice_path *p = &v->paths[path];

	if (capture)
		p->tx_port = index;
	else
		p->rx_port = index;
}
EXPORT_SYMBOL_GPL(q6voice_set_port);

u32 q6voice_get_topology(struct q6voice *v, enum q6voice_path_type path,
			 bool capture)
{
	struct q6voice_path *p = &v->paths[path];

	if (capture)
		return p->tx_topo;
	else
		return p->rx_topo;
}
EXPORT_SYMBOL_GPL(q6voice_get_topology);

void q6voice_set_topology(struct q6voice *v, enum q6voice_path_type path,
			  bool capture, u32 topo)
{
	struct q6voice_path *p = &v->paths[path];

	if (capture)
		p->tx_topo = topo;
	else
		p->rx_topo = topo;
}
EXPORT_SYMBOL_GPL(q6voice_set_topology);

MODULE_AUTHOR("Stephan Gerhold <stephan@gerhold.net>");
MODULE_DESCRIPTION("Q6Voice driver");
MODULE_LICENSE("GPL");
