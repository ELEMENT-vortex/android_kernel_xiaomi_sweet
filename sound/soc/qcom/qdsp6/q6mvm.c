// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2012-2017, The Linux Foundation. All rights reserved.
// Copyright (c) 2020, Stephan Gerhold

#include <linux/completion.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/soc/qcom/apr.h>
#include "q6mvm.h"
#include "q6voice-common.h"

#define VSS_IMVM_CMD_CREATE_PASSIVE_CONTROL_SESSION	0x000110FF

struct vss_imvm_cmd_create_control_session_cmd {
	struct apr_hdr hdr;

	/* A variable-sized stream name. */
	char name[20];
} __packed;

#define VSS_IMVM_CMD_SET_POLICY_DUAL_CONTROL		0x00011327

/* This command is required to let MVM know who is in control of session. */
struct vss_imvm_cmd_set_policy_dual_control_cmd {
	struct apr_hdr hdr;

	/* Set to TRUE to enable modem state machine control */
	bool enable;
} __packed;

#define VSS_IMVM_CMD_ATTACH_VOCPROC			0x0001123E
#define VSS_IMVM_CMD_DETACH_VOCPROC			0x0001123F

/*
 * Attach/detach a vocproc to the MVM.
 * The MVM will symmetrically connect/disconnect this vocproc
 * to/from all the streams currently attached to it.
 */
struct vss_imvm_cmd_attach_vocproc_cmd {
	struct apr_hdr hdr;

	/* Handle of vocproc being attached. */
	u16 handle;
} __packed;

#define VSS_IMVM_CMD_START_VOICE			0x00011190
#define VSS_IMVM_CMD_STOP_VOICE				0x00011192

const char *q6mvm_session_name(enum q6voice_path_type path)
{
	switch (path) {
	case Q6VOICE_PATH_VOICE:
		return "default modem voice";
	case Q6VOICE_PATH_VOIP:
		return "10004000";
	case Q6VOICE_PATH_VOLTE:
		return "10C02000";
	case Q6VOICE_PATH_VOICE2:
		return "10DC1000";
	case Q6VOICE_PATH_QCHAT:
		return "10803000";
	case Q6VOICE_PATH_VOWLAN:
		return "10002000";
	case Q6VOICE_PATH_VOICEMMODE1:
		return "11C05000";
	case Q6VOICE_PATH_VOICEMMODE2:
		return "11DC5000";
	default:
		return NULL;
	}
}

EXPORT_SYMBOL_GPL(q6mvm_session_name);

static int q6mvm_set_dual_control(struct q6voice_session *mvm)
{
	struct vss_imvm_cmd_set_policy_dual_control_cmd cmd = { };

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IMVM_CMD_SET_POLICY_DUAL_CONTROL;

	cmd.enable = true;

	return q6voice_common_send(mvm, &cmd.hdr);
}

struct q6voice_session *q6mvm_session_create(enum q6voice_path_type path)
{
	struct vss_imvm_cmd_create_control_session_cmd cmd = { };
	struct q6voice_session *mvm;
	const char *session_name;
	int ret;

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IMVM_CMD_CREATE_PASSIVE_CONTROL_SESSION;

	session_name = q6mvm_session_name(path);
	if (session_name)
		strscpy(cmd.name, session_name, sizeof(cmd.name));

	mvm = q6voice_session_create(Q6VOICE_SERVICE_MVM, path, &cmd.hdr);
	if (IS_ERR(mvm))
		return mvm;

	ret = q6mvm_set_dual_control(mvm);
	if (ret) {
		dev_err(mvm->dev, "failed to set dual control: %d\n", ret);
		q6voice_session_release(mvm);
		return ERR_PTR(ret);
	}

	return mvm;
}
EXPORT_SYMBOL_GPL(q6mvm_session_create);

int q6mvm_attach(struct q6voice_session *mvm, struct q6voice_session *cvp,
		 bool state)
{
	struct vss_imvm_cmd_attach_vocproc_cmd cmd = { };

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = state ? VSS_IMVM_CMD_ATTACH_VOCPROC : VSS_IMVM_CMD_DETACH_VOCPROC;

	cmd.handle = cvp->handle;

	return q6voice_common_send(mvm, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6mvm_attach);

int q6mvm_start(struct q6voice_session *mvm, bool state)
{
	struct apr_pkt cmd = { };

	cmd.hdr.pkt_size = APR_HDR_SIZE;
	cmd.hdr.opcode = state ? VSS_IMVM_CMD_START_VOICE : VSS_IMVM_CMD_STOP_VOICE;

	return q6voice_common_send(mvm, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6mvm_start);

/* Parar la voz un momento para cambiar de dispositivo; q6mvm_start() la sigue */
int q6mvm_pause(struct q6voice_session *mvm)
{
	return q6voice_common_cmd(mvm, 0x0001137D /* VSS_IMVM_CMD_PAUSE_VOICE */);
}
EXPORT_SYMBOL_GPL(q6mvm_pause);

struct vss_imemory_cmd_map_physical {
	struct apr_hdr hdr;
	u32 table_address_lsw;
	u32 table_address_msw;
	u32 table_size;
	u8 is_cached;
	u16 cache_line_size;
	u32 access_mask;
	u32 page_align;
	u8 min_data_width;
	u8 max_data_width;
} __packed;

/*
 * sweet: voice_map_memory_physical_cmd() del 4.14. La voz mapea por el MVM, y
 * no con una dirección sino con una tabla que la contiene.
 */
int q6mvm_map(struct q6voice_session *mvm, u64 tabla, u32 *handle)
{
	struct vss_imemory_cmd_map_physical cmd = { };
	int ret;

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IMEMORY_CMD_MAP_PHYSICAL;
	cmd.table_address_lsw = lower_32_bits(tabla);
	cmd.table_address_msw = upper_32_bits(tabla);
	/* un bloque (dirección y tamaño) y el descriptor de la tabla siguiente */
	cmd.table_size = 6 * sizeof(u32);
	cmd.is_cached = 1;
	cmd.cache_line_size = 128;
	cmd.access_mask = 3;
	cmd.page_align = 4096;
	cmd.min_data_width = 8;
	cmd.max_data_width = 64;

	mvm->map_handle = 0;
	ret = q6voice_common_send(mvm, &cmd.hdr);
	if (ret)
		return ret;
	if (!mvm->map_handle)
		return -EIO;
	*handle = mvm->map_handle;

	return 0;
}
EXPORT_SYMBOL_GPL(q6mvm_map);

int q6mvm_unmap(struct q6voice_session *mvm, u32 handle)
{
	struct {
		struct apr_hdr hdr;
		u32 mem_handle;
	} __packed cmd = { };

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_IMEMORY_CMD_UNMAP;
	cmd.mem_handle = handle;

	return q6voice_common_send(mvm, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6mvm_unmap);

/*
 * sweet: versión del servicio de voz (CVD), como voc_get_cvd_version() del
 * 4.14. La HAL la pide antes de cargar la ACDB y sin ella se cae.
 */
#define VSS_IVERSION_CMD_GET				0x00011378
#define VSS_IVERSION_RSP_GET				0x00011379
#define CVD_TIMEOUT_MS					500

static DEFINE_MUTEX(cvd_lock);		/* una consulta cada vez; protege cvd_adev */
static DECLARE_COMPLETION(cvd_lista);
static struct apr_device *cvd_adev;
static char cvd_version[Q6VOICE_CVD_VERSION_LEN];

void q6mvm_cvd_version(char *version)
{
	struct apr_pkt cmd = { };

	mutex_lock(&cvd_lock);
	if (!cvd_version[0] && cvd_adev) {
		cmd.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
						  APR_HDR_LEN(APR_HDR_SIZE),
						  APR_PKT_VER);
		cmd.hdr.pkt_size = APR_HDR_SIZE;
		cmd.hdr.opcode = VSS_IVERSION_CMD_GET;
		reinit_completion(&cvd_lista);
		if (apr_send_pkt(cvd_adev, &cmd) < 0 ||
		    !wait_for_completion_timeout(&cvd_lista,
						 msecs_to_jiffies(CVD_TIMEOUT_MS)))
			dev_warn(&cvd_adev->dev, "el DSP no dice la versión de voz\n");
		else
			dev_info(&cvd_adev->dev, "versión de voz (CVD) «%s»\n",
				 cvd_version);
	}
	/* lo mismo que da el 4.14 cuando el DSP no contesta */
	strscpy_pad(version, cvd_version[0] ? cvd_version : "0.0",
		    Q6VOICE_CVD_VERSION_LEN);
	mutex_unlock(&cvd_lock);
}
EXPORT_SYMBOL_GPL(q6mvm_cvd_version);

static int q6mvm_callback(struct apr_device *adev, struct apr_resp_pkt *data)
{
	const struct aprv2_ibasic_rsp_result_t *res = data->payload;

	if (data->hdr.opcode == VSS_IVERSION_RSP_GET) {
		size_t n = min_t(size_t, data->payload_size, sizeof(cvd_version) - 1);

		memcpy(cvd_version, data->payload, n);
		cvd_version[n] = '\0';
		complete(&cvd_lista);
		return 0;
	}
	if (data->hdr.opcode == APR_BASIC_RSP_RESULT &&
	    data->payload_size >= sizeof(*res) &&
	    res->opcode == VSS_IVERSION_CMD_GET) {
		complete(&cvd_lista);
		return 0;
	}

	return q6voice_common_callback(adev, data);
}

static int q6mvm_probe(struct apr_device *adev)
{
	int ret;

	ret = q6voice_common_probe(adev, Q6VOICE_SERVICE_MVM);
	if (ret)
		return ret;

	mutex_lock(&cvd_lock);
	cvd_adev = adev;
	mutex_unlock(&cvd_lock);

	return of_platform_populate(adev->dev.of_node, NULL, NULL, &adev->dev);
}

static void q6mvm_remove(struct apr_device *adev)
{
	mutex_lock(&cvd_lock);
	cvd_adev = NULL;
	mutex_unlock(&cvd_lock);
	of_platform_depopulate(&adev->dev);
	q6voice_common_remove(adev);
}

static const struct of_device_id q6mvm_device_id[]  = {
	{ .compatible = "qcom,q6mvm" },
	{},
};
MODULE_DEVICE_TABLE(of, q6mvm_device_id);

static struct apr_driver qcom_q6mvm_driver = {
	.probe = q6mvm_probe,
	.remove = q6mvm_remove,
	.callback = q6mvm_callback,
	.driver = {
		.name = "qcom-q6mvm",
		.of_match_table = of_match_ptr(q6mvm_device_id),
	},
};

module_apr_driver(qcom_q6mvm_driver);
MODULE_DESCRIPTION("Q6 Multimode Voice Manager");
MODULE_LICENSE("GPL");
