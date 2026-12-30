// SPDX-License-Identifier: GPL-2.0-only
/*
 * sweet: proximidad por ultrasonido de Xiaomi (MIUS) para el sweet.
 *
 * El teléfono no tiene sensor de proximidad propio. El altavoz de arriba emite
 * un tono que no se oye, el micro de arriba (AMIC3) lo recoge a 96 kHz y un
 * módulo que ya viene dentro del firmware del ADSP (AFEMIUS) calcula si hay
 * algo cerca. Aquí no se procesa sonido: solo se enciende ese módulo y se pasa
 * su respuesta a la HAL de sensores de la ROM. Son las tres piezas que en el
 * 4.14 estaban en techpack/audio/dsp/mius, dsp/apr_mius.c y
 * drivers/iio/proximity/us_prox.c:
 *
 * - el dispositivo IIO «distance», que lee sensors.mius.proximity.so;
 * - los controles «Mi_Ultrasound ...», que mueve la HAL de audio de la ROM;
 * - dos PCM sin datos que mantienen abiertos el altavoz y el micro.
 *
 * Sin el nodo «vortex,q6mius» en el DT no se registra nada.
 */
#include <linux/iio/buffer.h>
#include <linux/iio/iio.h>
#include <linux/iio/kfifo_buf.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/timekeeping.h>
#include <sound/pcm.h>
#include <sound/soc.h>
#include <dt-bindings/sound/qcom,q6afe.h>
#include "q6afe.h"

#define MIUS_PORT		TX_CODEC_DMA_TX_4
#define MIUS_MODULE_TX		0x1000A211
#define MIUS_PSEUDOPORT_RX	0x8001
#define MIUS_PSEUDOPORT_TX	0x8002

/* Parámetros del módulo (mius_data_io.h) */
enum mius_param {
	MIUS_ENABLE = 1,
	MIUS_SET_PARAMS,
	MIUS_DEBUG_LEVEL = 4,
	MIUS_RAMP_DOWN,
	MIUS_SUSPEND,
	MIUS_CALIBRATION,
	MIUS_MODE,
	MIUS_UPLOAD_NONE,
};

/* Tipos dentro de MIUS_SET_PARAMS (mius_mixer_controls.h) */
#define MSC_MICROPHONE_INDEX	4
#define MSC_CUSTOM_SETTING_1	17
#define MSC_EXTERNAL_EVENT	35
#define MSC_DEBUG_MODE		38
#define MSC_RX_DEVICE		43

#define MIUS_CALIBRATION_SIZE	56

/* ------------------------- Sensor IIO «distance» ------------------------- */

/*
 * El ADSP y sensors.mius.proximity.so usan 0 = lejos y 1 = cerca. El 4.14
 * mandaba un 5 para «cerca»; la HAL no conoce ese valor y deja la distancia
 * sin escribir (sale 0 solo si la memoria ya estaba a cero).
 */
struct mius_prox {
	bool near;
};

/* La HAL espera 16 bytes: dato, relleno y la hora desde el arranque */
struct mius_sample {
	u16 near;
	u16 unused[3];
	s64 timestamp;
} __aligned(8);

static struct iio_dev *mius_iio;

static const struct iio_chan_spec mius_channels[] = {
	{
		.type = IIO_PROXIMITY,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
		.scan_index = 0,
		.scan_type = {
			.sign = 'u',
			.realbits = 16,
			.storagebits = 16,
			.endianness = IIO_LE,
		},
	},
	IIO_CHAN_SOFT_TIMESTAMP(2),
};

static int mius_read_raw(struct iio_dev *idev, struct iio_chan_spec const *chan,
			 int *val, int *val2, long mask)
{
	struct mius_prox *prox = iio_priv(idev);

	if (mask != IIO_CHAN_INFO_RAW || chan->type != IIO_PROXIMITY)
		return -EINVAL;

	*val = prox->near;
	return IIO_VAL_INT;
}

static const struct iio_info mius_info = {
	.read_raw = mius_read_raw,
};

static void mius_event(const void *payload, size_t size)
{
	struct mius_sample sample = {};
	const __le32 *p = payload;
	struct mius_prox *prox;
	u32 value;

	/* Módulo, parámetro, tamaño y dato */
	if (!mius_iio || size < 4 * sizeof(*p))
		return;

	prox = iio_priv(mius_iio);
	value = le32_to_cpu(p[3]);
	/* Con otro valor, el 4.14 cambia el último */
	prox->near = value > 1 ? !prox->near : value;

	dev_dbg(&mius_iio->dev, "módulo %#x parámetro %u dato %u: %s\n",
		le32_to_cpu(p[0]), le32_to_cpu(p[1]), value,
		prox->near ? "cerca" : "lejos");

	sample.near = prox->near;
	sample.timestamp = ktime_get_boottime_ns();
	iio_push_to_buffers(mius_iio, &sample);
}

/* ueventd da permiso a /sys/devices/platform/us_prox.0/iio:device* */
static int mius_prox_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct iio_dev *idev;
	int ret;

	idev = devm_iio_device_alloc(dev, sizeof(struct mius_prox));
	if (!idev)
		return -ENOMEM;

	idev->name = "distance";
	idev->info = &mius_info;
	idev->channels = mius_channels;
	idev->num_channels = ARRAY_SIZE(mius_channels);
	idev->modes = INDIO_DIRECT_MODE;

	ret = devm_iio_kfifo_buffer_setup(dev, idev, NULL);
	if (ret)
		return ret;

	ret = devm_iio_device_register(dev, idev);
	if (ret)
		return ret;

	mius_iio = idev;
	q6afe_set_us_event(mius_event);
	return 0;
}

static struct platform_driver mius_prox_driver = {
	.probe = mius_prox_probe,
	.driver = {
		.name = "us_prox",
		.suppress_bind_attrs = true,
	},
};

/* --------------------- Controles que mueve la HAL de audio ---------------- */

struct q6mius {
	struct device *dev;
	struct mutex lock;
	bool tx_port, rx_port;
	int values[16];
	u8 calibration[MIUS_CALIBRATION_SIZE];
};

enum mius_ctl {
	CTL_ENABLE,
	CTL_RAMP_DOWN,
	CTL_TX_PORT,
	CTL_RX_PORT,
	CTL_SUSPEND,
	CTL_REPORT_NONE,
	CTL_MODE,
	CTL_LOG_LEVEL,
	CTL_EVENT,
	CTL_MIC_INDEX,
	CTL_RX_DEVICE,
	CTL_DEBUG_MODE,
	CTL_CUSTOM_1,
};

static int mius_send(struct q6mius *m, u32 param, const void *data, size_t size)
{
	int ret = q6afe_port_send_param(m->dev, MIUS_PORT, MIUS_MODULE_TX,
					param, data, size);

	dev_dbg(m->dev, "parámetro %u = %d: %d\n", param, *(const s32 *)data, ret);
	return ret;
}

static int mius_send_value(struct q6mius *m, u32 param, int value)
{
	s32 msg[4] = { value };

	return mius_send(m, param, msg, sizeof(msg));
}

static int mius_send_config(struct q6mius *m, s32 type, int value)
{
	s32 msg[3] = { type, value };

	return mius_send(m, MIUS_SET_PARAMS, msg, sizeof(msg));
}

static int mius_pseudoport(struct q6mius *m, bool *now, u16 port, bool on)
{
	int ret;

	if (*now == on)
		return 0;

	ret = q6afe_pseudoport(m->dev, port, on);
	if (!ret || !on)
		*now = on;
	return ret;
}

static int mius_apply(struct q6mius *m, enum mius_ctl ctl, int value)
{
	s32 ramp[2] = { 1 };
	int ret;

	switch (ctl) {
	case CTL_ENABLE:
		return mius_send_value(m, MIUS_ENABLE, !!value);
	case CTL_RAMP_DOWN:
		return value ? mius_send(m, MIUS_RAMP_DOWN, ramp, sizeof(ramp)) : 0;
	case CTL_TX_PORT:
		return mius_pseudoport(m, &m->tx_port, MIUS_PSEUDOPORT_TX, value);
	case CTL_RX_PORT:
		return mius_pseudoport(m, &m->rx_port, MIUS_PSEUDOPORT_RX, value);
	case CTL_SUSPEND:
		ret = mius_send_value(m, MIUS_SUSPEND, !!value);
		/*
		 * Al apagar el sensor, la HAL manda Enable=0 y después
		 * Suspend=0. Para el ADSP eso es reanudar: vuelve a encender
		 * el módulo, que sigue emitiendo con cualquier sonido del
		 * altavoz. Si está apagado, se apaga otra vez.
		 */
		if (!ret && !value && !m->values[CTL_ENABLE])
			ret = mius_send_value(m, MIUS_ENABLE, 0);
		return ret;
	case CTL_REPORT_NONE:
		return mius_send_value(m, MIUS_UPLOAD_NONE, !!value);
	case CTL_MODE:
		return mius_send_value(m, MIUS_MODE, value);
	case CTL_LOG_LEVEL:
		return mius_send_value(m, MIUS_DEBUG_LEVEL, value);
	case CTL_EVENT:
		return mius_send_config(m, MSC_EXTERNAL_EVENT, value);
	case CTL_MIC_INDEX:
		return mius_send_config(m, MSC_MICROPHONE_INDEX, value);
	case CTL_RX_DEVICE:
		return mius_send_config(m, MSC_RX_DEVICE, value);
	case CTL_DEBUG_MODE:
		return mius_send_config(m, MSC_DEBUG_MODE, value);
	case CTL_CUSTOM_1:
		return mius_send_config(m, MSC_CUSTOM_SETTING_1, value);
	}
	return -EINVAL;
}

static int mius_ctl_info(struct snd_kcontrol *kc, struct snd_ctl_elem_info *uinfo)
{
	static const char * const onoff[] = { "Off", "On" };

	if (kc->private_value <= CTL_RX_PORT)
		return snd_ctl_enum_info(uinfo, 1, ARRAY_SIZE(onoff), onoff);

	uinfo->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	uinfo->count = 1;
	uinfo->value.integer.max = S32_MAX;
	return 0;
}

static int mius_ctl_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uc)
{
	struct q6mius *m = snd_soc_component_get_drvdata(snd_kcontrol_chip(kc));

	if (kc->private_value <= CTL_RX_PORT)
		uc->value.enumerated.item[0] = m->values[kc->private_value];
	else
		uc->value.integer.value[0] = m->values[kc->private_value];
	return 0;
}

static int mius_ctl_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uc)
{
	struct q6mius *m = snd_soc_component_get_drvdata(snd_kcontrol_chip(kc));
	enum mius_ctl ctl = kc->private_value;
	bool changed;
	long value;
	int ret;

	if (ctl <= CTL_RX_PORT)
		value = uc->value.enumerated.item[0];
	else
		value = uc->value.integer.value[0];
	if (value < 0 || value > (ctl <= CTL_RX_PORT ? 1 : S32_MAX))
		return -EINVAL;

	mutex_lock(&m->lock);
	ret = mius_apply(m, ctl, value);
	changed = m->values[ctl] != value;
	/* RampDown es un pulso: siempre se lee apagado */
	if (!ret && ctl != CTL_RAMP_DOWN)
		m->values[ctl] = value;
	mutex_unlock(&m->lock);

	return ret < 0 ? ret : changed;
}

static int mius_cal_get(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uc)
{
	struct q6mius *m = snd_soc_component_get_drvdata(snd_kcontrol_chip(kc));

	memcpy(uc->value.bytes.data, m->calibration, sizeof(m->calibration));
	return 0;
}

static int mius_cal_put(struct snd_kcontrol *kc, struct snd_ctl_elem_value *uc)
{
	struct q6mius *m = snd_soc_component_get_drvdata(snd_kcontrol_chip(kc));
	int ret;

	mutex_lock(&m->lock);
	memcpy(m->calibration, uc->value.bytes.data, sizeof(m->calibration));
	ret = mius_send(m, MIUS_CALIBRATION, m->calibration,
			sizeof(m->calibration));
	mutex_unlock(&m->lock);

	return ret < 0 ? ret : 1;
}

#define MIUS_CTL(xname, ctl) {					\
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,			\
	.name = "Mi_Ultrasound " xname, .info = mius_ctl_info,	\
	.get = mius_ctl_get, .put = mius_ctl_put, .private_value = ctl }

static const struct snd_kcontrol_new mius_controls[] = {
	MIUS_CTL("Enable", CTL_ENABLE),
	MIUS_CTL("RampDown", CTL_RAMP_DOWN),
	MIUS_CTL("Tx Port", CTL_TX_PORT),
	MIUS_CTL("Rx Port", CTL_RX_PORT),
	MIUS_CTL("Suspend", CTL_SUSPEND),
	MIUS_CTL("ReportNone", CTL_REPORT_NONE),
	MIUS_CTL("Mode", CTL_MODE),
	MIUS_CTL("Log Level", CTL_LOG_LEVEL),
	MIUS_CTL("Event", CTL_EVENT),
	MIUS_CTL("Microphone Index", CTL_MIC_INDEX),
	MIUS_CTL("Rx Device", CTL_RX_DEVICE),
	MIUS_CTL("Debug Mode", CTL_DEBUG_MODE),
	MIUS_CTL("Custom Setting 1", CTL_CUSTOM_1),
	SND_SOC_BYTES_EXT("Mi_Ultrasound Calibration Data",
			  MIUS_CALIBRATION_SIZE, mius_cal_get, mius_cal_put),
};

/* ------------- PCM sin datos que abren el altavoz y el micro -------------- */

static const struct snd_pcm_hardware mius_pcm_hardware = {
	.info = SNDRV_PCM_INFO_INTERLEAVED,
	.buffer_bytes_max = 4096 * 4,
	.period_bytes_min = 256,
	.period_bytes_max = 4096,
	.periods_min = 2,
	.periods_max = 8,
};

static int mius_pcm_open(struct snd_soc_component *component,
			 struct snd_pcm_substream *substream)
{
	substream->runtime->hw = mius_pcm_hardware;
	return 0;
}

/* Nadie escribe en la salida: sin esto ALSA no la deja arrancar (-EPIPE) */
static int mius_dai_prepare(struct snd_pcm_substream *substream,
			    struct snd_soc_dai *dai)
{
	if (substream->stream == SNDRV_PCM_STREAM_PLAYBACK && substream->runtime)
		substream->runtime->stop_threshold = substream->runtime->boundary;
	return 0;
}

static const struct snd_soc_dai_ops mius_dai_ops = {
	.prepare = mius_dai_prepare,
};

static struct snd_soc_dai_driver mius_dais[] = {
	{
		.name = "MIUS_RX",
		.playback = {
			.stream_name = "MIUS Playback",
			.formats = SNDRV_PCM_FMTBIT_S16_LE,
			.rates = SNDRV_PCM_RATE_48000 | SNDRV_PCM_RATE_96000,
			.channels_min = 1,
			.channels_max = 2,
		},
		.ops = &mius_dai_ops,
		.vx_abre_sin_be = 1,
	}, {
		.name = "MIUS_TX",
		.capture = {
			.stream_name = "MIUS Capture",
			.formats = SNDRV_PCM_FMTBIT_S16_LE,
			.rates = SNDRV_PCM_RATE_48000 | SNDRV_PCM_RATE_96000,
			.channels_min = 1,
			.channels_max = 2,
		},
		.ops = &mius_dai_ops,
		.vx_abre_sin_be = 1,
	},
};

static const struct snd_kcontrol_new mius_rx_switch =
	SOC_DAPM_SINGLE_VIRT("Switch", 1);

static const struct snd_soc_dapm_widget mius_widgets[] = {
	SND_SOC_DAPM_AIF_IN("MIUS_DL", "MIUS Playback", 0, SND_SOC_NOPM, 0, 0),
	SND_SOC_DAPM_AIF_OUT("MIUS_UL", "MIUS Capture", 0, SND_SOC_NOPM, 0, 0),
	/* Mismo nombre que en el 4.14: lo usa la ruta ultrasound-proximity-output */
	SND_SOC_DAPM_SWITCH("PRI_MI2S_RX_DL_HL", SND_SOC_NOPM, 0, 0,
			    &mius_rx_switch),
};

static const struct snd_soc_dapm_route mius_routes[] = {
	{ "PRI_MI2S_RX_DL_HL", "Switch", "MIUS_DL" },
	{ "PRI_MI2S_RX", NULL, "PRI_MI2S_RX_DL_HL" },
	{ "MIUS_UL", NULL, "TX_CODEC_DMA_TX_4" },
};

static const struct snd_soc_component_driver mius_component = {
	.name = "q6mius",
	.open = mius_pcm_open,
	.controls = mius_controls,
	.num_controls = ARRAY_SIZE(mius_controls),
	.dapm_widgets = mius_widgets,
	.num_dapm_widgets = ARRAY_SIZE(mius_widgets),
	.dapm_routes = mius_routes,
	.num_dapm_routes = ARRAY_SIZE(mius_routes),
	/* Las rutas enlazan con los puertos de q6afe-dai */
	.probe_order = SND_SOC_COMP_ORDER_LATE,
};

static int q6mius_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct q6mius *m;

	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;

	m->dev = dev;
	mutex_init(&m->lock);
	dev_set_drvdata(dev, m);

	return devm_snd_soc_register_component(dev, &mius_component, mius_dais,
					       ARRAY_SIZE(mius_dais));
}

static const struct of_device_id q6mius_of_match[] = {
	{ .compatible = "vortex,q6mius" },
	{}
};
MODULE_DEVICE_TABLE(of, q6mius_of_match);

static struct platform_driver q6mius_driver = {
	.probe = q6mius_probe,
	.driver = {
		.name = "q6mius",
		.of_match_table = q6mius_of_match,
	},
};

/*
 * La HAL de sensores busca «distance» una sola vez, al arrancar, y el ADSP
 * puede tardar más que ella: el sensor se registra ya aquí, sin esperarlo.
 */
static int __init q6mius_init(void)
{
	struct device_node *np =
		of_find_matching_node(NULL, q6mius_of_match);
	struct platform_device *pdev;
	int ret;

	if (!np)
		return 0;
	of_node_put(np);

	ret = platform_driver_register(&mius_prox_driver);
	if (ret)
		return ret;

	pdev = platform_device_register_simple("us_prox", 0, NULL, 0);
	if (IS_ERR(pdev)) {
		platform_driver_unregister(&mius_prox_driver);
		return PTR_ERR(pdev);
	}

	return platform_driver_register(&q6mius_driver);
}
device_initcall(q6mius_init);

MODULE_DESCRIPTION("sweet: proximidad por ultrasonido de Xiaomi (MIUS)");
MODULE_LICENSE("GPL");
