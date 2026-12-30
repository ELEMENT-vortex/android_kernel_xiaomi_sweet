/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _Q6_VOICE_COMMON_H
#define _Q6_VOICE_COMMON_H

#include <linux/soc/qcom/apr.h>
#include "q6voice.h"

enum q6voice_service_type {
	Q6VOICE_SERVICE_MVM,
	Q6VOICE_SERVICE_CVP,
	Q6VOICE_SERVICE_CVS,
	Q6VOICE_SERVICE_COUNT
};

struct q6voice_service;

struct q6voice_session {
	struct device *dev;
	struct q6voice_service *svc;
	struct kref refcount;

	u16 port;
	u16 handle;

	wait_queue_head_t wait;

	/* Protect expected_opcode and result */
	spinlock_t lock;
	u32 expected_opcode;
	u32 result;
	/* VSS_IMEMORY_RSP_MAP: la memoria que acaba de mapear el DSP */
	u32 map_handle;
};

/* Formato de un extremo del vocproc, como voc_set_device_config() del 4.14 */
#define Q6VOICE_FMT_CANALES	8
struct q6voice_fmt {
	u16 port_id;
	u16 ch;
	u16 bits;
	u32 rate;
	u8 map[Q6VOICE_FMT_CANALES];
};

/* Órdenes de la memoria compartida (MVM) */
#define VSS_IMEMORY_CMD_MAP_PHYSICAL	0x00011334
#define VSS_IMEMORY_RSP_MAP		0x00011336
#define VSS_IMEMORY_CMD_UNMAP		0x00011337

int q6voice_common_probe(struct apr_device *adev, enum q6voice_service_type type);
void q6voice_common_remove(struct apr_device *adev);

int q6voice_common_callback(struct apr_device *adev, struct apr_resp_pkt *data);
int q6voice_common_send(struct q6voice_session *s, struct apr_hdr *hdr);
int q6voice_common_set_mute(struct q6voice_session *s, bool tx, bool mute,
			    u16 ramp_ms);
int q6voice_common_set_rx_step(struct q6voice_session *s, u32 step, u16 ramp_ms);
int q6voice_common_cmd(struct q6voice_session *s, u32 opcode);
int q6voice_common_register_cal(struct q6voice_session *s, u32 opcode, u32 handle,
				u64 phys, u32 size, const void *col, u32 col_size);

struct q6voice_session *q6voice_session_create(enum q6voice_service_type type,
					       enum q6voice_path_type path,
					       struct apr_hdr *hdr);
void q6voice_session_release(struct q6voice_session *s);

#endif /* _Q6_VOICE_COMMON_H */
