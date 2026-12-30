// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2012-2017, The Linux Foundation. All rights reserved.
// Copyright (c) 2020, Stephan Gerhold

#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/string.h>
#include <linux/soc/qcom/apr.h>
#include "q6cvp.h"
#include "q6voice-common.h"

#define VSS_IVOCPROC_DIRECTION_RX	0
#define VSS_IVOCPROC_DIRECTION_TX	1
#define VSS_IVOCPROC_DIRECTION_RX_TX	2

#define VSS_IVOCPROC_PORT_ID_NONE	0xFFFF

#define VSS_IVOCPROC_TOPOLOGY_ID_NONE			0x00010F70
#define VSS_IVOCPROC_TOPOLOGY_ID_TX_SM_ECNS		0x00010F71
#define VSS_IVOCPROC_TOPOLOGY_ID_TX_DM_FLUENCE		0x00010F72

#define VSS_IVOCPROC_TOPOLOGY_ID_RX_DEFAULT		0x00010F77

#define VSS_IVOCPROC_VOCPROC_MODE_EC_INT_MIXING		0x00010F7C
#define VSS_IVOCPROC_VOCPROC_MODE_EC_EXT_MIXING		0x00010F7D

#define VSS_ICOMMON_CAL_NETWORK_ID_NONE			0x0001135E

#define VSS_IVOCPROC_CMD_ENABLE				0x000100C6
#define VSS_IVOCPROC_CMD_DISABLE			0x000110E1

#define VSS_IVOCPROC_CMD_CREATE_FULL_CONTROL_SESSION_V2	0x000112BF
#define VSS_IVOCPROC_CMD_CREATE_FULL_CONTROL_SESSION_V3	0x00013169

#define VSS_IVOCPROC_CMD_TOPOLOGY_COMMIT		0x00013198

#define VSS_IVOCPROC_CMD_SET_DEVICE_V3			0x0001316A

#define VSS_ICOMMON_CMD_SET_PARAM_V2			0x0001133D

#define AUDPROC_MODULE_ID_MFC				0x00010912
#define AUDPROC_PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT	0x00010913
#define AUDPROC_CHMIXER_PARAM_ID_COEFF			0x00010342

#define VSS_MODULE_CVD_GENERIC				0x0001316E

#define VSS_PARAM_VOCPROC_RX_CHANNEL_INFO		0x0001328F
#define VSS_PARAM_VOCPROC_TX_CHANNEL_INFO		0x0001328E
#define VSS_PARAM_VOCPROC_EC_REF_CHANNEL_INFO		0x00013290
#define VSS_PARAM_RX_PORT_ENDPOINT_MEDIA_INFO		0x00013254
#define VSS_PARAM_TX_PORT_ENDPOINT_MEDIA_INFO		0x00013253

#define VOC_SET_MEDIA_FORMAT_PARAM_TOKEN		2

#define VSS_NUM_CHANNELS_MAX 8

struct vss_ivocproc_cmd_create_full_control_session_v2_cmd {
	struct apr_hdr hdr;

	/*
	 * Vocproc direction. The supported values:
	 * VSS_IVOCPROC_DIRECTION_RX
	 * VSS_IVOCPROC_DIRECTION_TX
	 * VSS_IVOCPROC_DIRECTION_RX_TX
	 */
	u16 direction;

	/*
	 * Tx device port ID to which the vocproc connects. If a port ID is
	 * not being supplied, set this to #VSS_IVOCPROC_PORT_ID_NONE.
	 */
	u16 tx_port_id;

	/*
	 * Tx path topology ID. If a topology ID is not being supplied, set
	 * this to #VSS_IVOCPROC_TOPOLOGY_ID_NONE.
	 */
	u32 tx_topology_id;

	/*
	 * Rx device port ID to which the vocproc connects. If a port ID is
	 * not being supplied, set this to #VSS_IVOCPROC_PORT_ID_NONE.
	 */
	u16 rx_port_id;

	/*
	 * Rx path topology ID. If a topology ID is not being supplied, set
	 * this to #VSS_IVOCPROC_TOPOLOGY_ID_NONE.
	 */
	u32 rx_topology_id;

	/* Voice calibration profile ID. */
	u32 profile_id;

	/*
	 * Vocproc mode. The supported values:
	 * VSS_IVOCPROC_VOCPROC_MODE_EC_INT_MIXING
	 * VSS_IVOCPROC_VOCPROC_MODE_EC_EXT_MIXING
	 */
	u32 vocproc_mode;

	/*
	 * Port ID to which the vocproc connects for receiving echo
	 * cancellation reference signal. If a port ID is not being supplied,
	 * set this to #VSS_IVOCPROC_PORT_ID_NONE. This parameter value is
	 * ignored when the vocproc_mode parameter is set to
	 * VSS_IVOCPROC_VOCPROC_MODE_EC_INT_MIXING.
	 */
	u16 ec_ref_port_id;

	/*
	 * Session name string used to identify a session that can be shared
	 * with passive controllers (optional).
	 */
	char name[20];
} __packed;

struct vss_param_endpoint_media_format_info {
	u32 port_id;
	u16 num_channels;
	u16 bits_per_sample;
	u32 sample_rate;
	u8 channel_mapping[VSS_NUM_CHANNELS_MAX];
} __packed;

struct vss_param_vocproc_dev_channel_info {
	u32 num_channels;
	u32 bits_per_sample;
	u8 channel_mapping[VSS_NUM_CHANNELS_MAX];
} __packed;

struct vss_icommon_param_data {
	u32 module_id;
	u32 param_id;
	u16 param_size;
	u16 reserved;

	/* el mayor de los que se mandan así (MFC: 24 bytes) */
	u8 data[32];
} __packed;

struct vss_icommon_cmd_set_param_v2_cmd {
	struct apr_hdr hdr;

	/*
	 * Pointer to the unique identifier for an address. What type of
	 * address? DMA? Device-specific memory? Please direct inquiries of
	 * this type to the SoC manufacturer.
	 *
	 * Anyway, the most important information for this parameter is that
	 * this field is set to zero if the data is in-band, i.e. in the same
	 * packet.
	 */
	u32 mem_handle;

	/*
	 * This field is ignored if you are only paying attention to this
	 * documentation of the fields. Otherwise, refer to your own
	 * documentation. I did not ask for this, and will not fully document
	 * it if its accuracy cannot be measured.
	 */
	u64 mem_address;

	/*
	 * Just set this to the size of the parameter data.
	 */
	u32 mem_size;

	struct vss_icommon_param_data param_data;
} __packed;

/*
 * Endpoint format the vocproc is told about with CVD 2.3 and newer. It has to
 * match what the AFE ports were configured with by the backend dai-links: the
 * sm8250 machine driver fixes every backend at 48 kHz, 2 channels, S16_LE.
 * Writable so a different combination can be tried between two calls without
 * rebuilding (the values are read when a call starts).
 */
static unsigned int rx_channels = 2;
module_param(rx_channels, uint, 0644);
MODULE_PARM_DESC(rx_channels, "RX (earpiece/speaker) endpoint channels, 1..8 (default 2)");

static unsigned int tx_channels = 1;
module_param(tx_channels, uint, 0644);
MODULE_PARM_DESC(tx_channels, "TX (microphone) endpoint channels, 1..8 (default 1)");

static unsigned int sample_rate = 48000;
module_param(sample_rate, uint, 0644);
MODULE_PARM_DESC(sample_rate, "RX/TX endpoint sample rate in Hz (default 48000)");

#define PCM_CHANNEL_FL	1
#define PCM_CHANNEL_FR	2
#define PCM_CHANNEL_FC	3

static unsigned int q6cvp_channels(bool is_tx)
{
	unsigned int ch = is_tx ? tx_channels : rx_channels;

	return clamp(ch, 1U, (unsigned int)VSS_NUM_CHANNELS_MAX);
}

/*
 * Position of a mono endpoint. Downstream says FC, but the machine driver runs
 * every backend as FL/FR, and the vocproc then finds no FC channel in the
 * port: the uplink stayed silent. The original SDM670 code said FL.
 */
static unsigned int mono_channel = PCM_CHANNEL_FL;
module_param(mono_channel, uint, 0644);
MODULE_PARM_DESC(mono_channel, "PCM channel position of a mono endpoint: 1 = FL (default), 3 = FC");

static void q6cvp_channel_map(u8 *map, unsigned int ch)
{
	unsigned int i;

	memset(map, 0, VSS_NUM_CHANNELS_MAX);

	if (ch == 1) {
		map[0] = mono_channel;
		return;
	}

	for (i = 0; i < ch; i++)
		map[i] = PCM_CHANNEL_FL + i;
}

static struct q6voice_session *
q6cvp_create_full_control(u32 opcode, enum q6voice_path_type path,
			  u16 tx_port, u16 rx_port, u32 tx_topo, u32 rx_topo)
{
	struct vss_ivocproc_cmd_create_full_control_session_v2_cmd cmd = { };

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = opcode;

	cmd.tx_topology_id = tx_topo;
	cmd.rx_topology_id = rx_topo;

	cmd.direction = VSS_IVOCPROC_DIRECTION_RX_TX;
	cmd.tx_port_id = tx_port;
	cmd.rx_port_id = rx_port;
	cmd.profile_id = VSS_ICOMMON_CAL_NETWORK_ID_NONE;
	cmd.vocproc_mode = VSS_IVOCPROC_VOCPROC_MODE_EC_INT_MIXING;
	cmd.ec_ref_port_id = VSS_IVOCPROC_PORT_ID_NONE;

	return q6voice_session_create(Q6VOICE_SERVICE_CVP, path, &cmd.hdr);
}

struct q6voice_session *q6cvp_session_create(enum q6voice_path_type path,
					     u16 tx_port, u16 rx_port,
					     u32 tx_topo, u32 rx_topo)
{
	return q6cvp_create_full_control(VSS_IVOCPROC_CMD_CREATE_FULL_CONTROL_SESSION_V2,
					 path, tx_port, rx_port, tx_topo, rx_topo);
}
EXPORT_SYMBOL_GPL(q6cvp_session_create);

struct q6voice_session *q6cvp_session_create_v3(enum q6voice_path_type path,
						u16 tx_port, u16 rx_port,
						u32 tx_topo, u32 rx_topo)
{
	/*
	 * According to downstream, the v3 parameters are the exact same, with
	 * the only difference being the opcode.
	 */
	return q6cvp_create_full_control(VSS_IVOCPROC_CMD_CREATE_FULL_CONTROL_SESSION_V3,
					 path, tx_port, rx_port, tx_topo, rx_topo);
}
EXPORT_SYMBOL_GPL(q6cvp_session_create_v3);

/* Lo que se dice sin calibración de la ROM: los parámetros de este módulo */
void q6cvp_default_fmt(struct q6voice_fmt *f, u16 port_id, bool is_tx)
{
	f->port_id = port_id;
	f->ch = q6cvp_channels(is_tx);
	f->bits = 16;
	f->rate = sample_rate;
	q6cvp_channel_map(f->map, f->ch);
}
EXPORT_SYMBOL_GPL(q6cvp_default_fmt);

struct vss_ivocproc_cmd_set_device_v3 {
	struct apr_hdr hdr;
	u16 tx_port_id;
	u32 tx_topology_id;
	u16 rx_port_id;
	u32 rx_topology_id;
	u32 vocproc_mode;
	u16 ec_ref_port_id;
} __packed;

/*
 * sweet: cambiar de auricular a altavoz (o al revés) sin cortar la llamada.
 * Con la voz en pausa; después hay que repetir formato, commit y ajustes.
 */
int q6cvp_set_device(struct q6voice_session *cvp, u16 tx_port, u16 rx_port,
		     u32 tx_topo, u32 rx_topo)
{
	struct vss_ivocproc_cmd_set_device_v3 cmd = { };

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IVOCPROC_CMD_SET_DEVICE_V3;
	cmd.tx_port_id = tx_port;
	cmd.tx_topology_id = tx_topo;
	cmd.rx_port_id = rx_port;
	cmd.rx_topology_id = rx_topo;
	cmd.vocproc_mode = VSS_IVOCPROC_VOCPROC_MODE_EC_INT_MIXING;
	cmd.ec_ref_port_id = VSS_IVOCPROC_PORT_ID_NONE;

	return q6voice_common_send(cvp, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvp_set_device);

/* in-band parameter data: no memory handle, no address */
static int q6cvp_set_param(struct q6voice_session *cvp, u32 module, u32 param,
			   const void *data, u16 size)
{
	struct vss_icommon_cmd_set_param_v2_cmd cmd = { };

	if (size > sizeof(cmd.param_data.data))
		return -EINVAL;

	cmd.hdr.pkt_size = offsetof(struct vss_icommon_cmd_set_param_v2_cmd,
				    param_data.data) + size;
	cmd.hdr.opcode = VSS_ICOMMON_CMD_SET_PARAM_V2;
	cmd.mem_size = offsetof(struct vss_icommon_param_data, data) + size;
	cmd.param_data.module_id = module;
	cmd.param_data.param_id = param;
	cmd.param_data.param_size = size;
	memcpy(cmd.param_data.data, data, size);

	return q6voice_common_send(cvp, &cmd.hdr);
}

int q6cvp_send_channel_info(struct q6voice_session *cvp, enum q6cvp_dir dir,
			    const struct q6voice_fmt *f)
{
	static const u32 param[] = {
		[Q6CVP_RX] = VSS_PARAM_VOCPROC_RX_CHANNEL_INFO,
		[Q6CVP_TX] = VSS_PARAM_VOCPROC_TX_CHANNEL_INFO,
		[Q6CVP_EC] = VSS_PARAM_VOCPROC_EC_REF_CHANNEL_INFO,
	};
	struct vss_param_vocproc_dev_channel_info info = {
		.num_channels = f->ch,
		.bits_per_sample = f->bits,
	};

	memcpy(info.channel_mapping, f->map, sizeof(info.channel_mapping));

	return q6cvp_set_param(cvp, VSS_MODULE_CVD_GENERIC, param[dir],
			       &info, sizeof(info));
}
EXPORT_SYMBOL_GPL(q6cvp_send_channel_info);

int q6cvp_send_media_format(struct q6voice_session *cvp, enum q6cvp_dir dir,
			    const struct q6voice_fmt *f)
{
	struct vss_param_endpoint_media_format_info info = {
		.port_id = f->port_id,
		.num_channels = f->ch,
		.bits_per_sample = f->bits,
		.sample_rate = f->rate,
	};

	memcpy(info.channel_mapping, f->map, sizeof(info.channel_mapping));

	return q6cvp_set_param(cvp, VSS_MODULE_CVD_GENERIC,
			       dir == Q6CVP_TX ? VSS_PARAM_TX_PORT_ENDPOINT_MEDIA_INFO :
						 VSS_PARAM_RX_PORT_ENDPOINT_MEDIA_INFO,
			       &info, sizeof(info));
}
EXPORT_SYMBOL_GPL(q6cvp_send_media_format);

/*
 * sweet: la voz es mono; con una salida de dos canales el módulo MFC de la
 * topología la reparte a los dos (voice_send_cvp_mfc_config_cmd del 4.14).
 */
int q6cvp_send_mfc(struct q6voice_session *cvp, const struct q6voice_fmt *rx)
{
	struct {
		u32 index;
		u16 num_output_channels;
		u16 num_input_channels;
		u16 out_channel_map[2];
		u16 in_channel_map[1];
		u16 coeff[2][1];
		u16 reserved;
	} __packed mezcla = {
		.num_output_channels = rx->ch,
		.num_input_channels = 1,
		.out_channel_map = { PCM_CHANNEL_FL, PCM_CHANNEL_FR },
		.in_channel_map = { PCM_CHANNEL_FL },
		.coeff = { { 1 << 14 }, { 1 << 14 } },	/* ganancia 1 en Q14 */
	};
	struct {
		u32 sample_rate;
		u16 bits_per_sample;
		u16 num_channels;
		u16 channel_type[VSS_NUM_CHANNELS_MAX];
	} __packed salida = {
		.sample_rate = rx->rate,
		.bits_per_sample = 16,
		.num_channels = rx->ch,
	};
	int i, ret;

	if (rx->ch != 2)
		return 0;

	for (i = 0; i < VSS_NUM_CHANNELS_MAX; i++)
		salida.channel_type[i] = rx->map[i];

	ret = q6cvp_set_param(cvp, AUDPROC_MODULE_ID_MFC,
			      AUDPROC_CHMIXER_PARAM_ID_COEFF, &mezcla, sizeof(mezcla));
	if (ret)
		return ret;

	return q6cvp_set_param(cvp, AUDPROC_MODULE_ID_MFC,
			       AUDPROC_PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT,
			       &salida, sizeof(salida));
}
EXPORT_SYMBOL_GPL(q6cvp_send_mfc);

int q6cvp_topology_commit(struct q6voice_session *cvp)
{
	struct apr_pkt cmd = { };

	cmd.hdr.pkt_size = APR_HDR_SIZE;
	cmd.hdr.opcode = VSS_IVOCPROC_CMD_TOPOLOGY_COMMIT;

	return q6voice_common_send(cvp, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvp_topology_commit);

int q6cvp_enable(struct q6voice_session *cvp, bool state)
{
	struct apr_pkt cmd = { };

	cmd.hdr.pkt_size = APR_HDR_SIZE;
	cmd.hdr.opcode = state ? VSS_IVOCPROC_CMD_ENABLE : VSS_IVOCPROC_CMD_DISABLE;

	return q6voice_common_send(cvp, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvp_enable);

static int q6cvp_probe(struct apr_device *adev)
{
	return q6voice_common_probe(adev, Q6VOICE_SERVICE_CVP);
}

static const struct of_device_id q6cvp_device_id[]  = {
	{ .compatible = "qcom,q6cvp" },
	{},
};
MODULE_DEVICE_TABLE(of, q6cvp_device_id);

static struct apr_driver qcom_q6cvp_driver = {
	.probe = q6cvp_probe,
	.remove = q6voice_common_remove,
	.callback = q6voice_common_callback,
	.driver = {
		.name = "qcom-q6cvp",
		.of_match_table = of_match_ptr(q6cvp_device_id),
	},
};

module_apr_driver(qcom_q6cvp_driver);

MODULE_AUTHOR("Stephan Gerhold <stephan@gerhold.net>");
MODULE_DESCRIPTION("Q6 Core Voice Processor");
MODULE_LICENSE("GPL");
