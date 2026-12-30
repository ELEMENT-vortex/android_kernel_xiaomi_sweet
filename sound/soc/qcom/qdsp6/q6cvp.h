/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _Q6_CVP_H
#define _Q6_CVP_H

#include "q6voice.h"

struct q6voice_session;
struct q6voice_fmt;

enum q6cvp_dir {
	Q6CVP_RX,
	Q6CVP_TX,
	Q6CVP_EC,	/* referencia de eco */
};

struct q6voice_session *q6cvp_session_create(enum q6voice_path_type path,
					     u16 tx_port, u16 rx_port,
					     u32 tx_topo, u32 rx_topo);
struct q6voice_session *q6cvp_session_create_v3(enum q6voice_path_type path,
						u16 tx_port, u16 rx_port,
						u32 tx_topo, u32 rx_topo);
void q6cvp_default_fmt(struct q6voice_fmt *f, u16 port_id, bool is_tx);
int q6cvp_set_device(struct q6voice_session *cvp, u16 tx_port, u16 rx_port,
		     u32 tx_topo, u32 rx_topo);
int q6cvp_send_channel_info(struct q6voice_session *cvp, enum q6cvp_dir dir,
			    const struct q6voice_fmt *f);
int q6cvp_send_media_format(struct q6voice_session *cvp, enum q6cvp_dir dir,
			    const struct q6voice_fmt *f);
int q6cvp_send_mfc(struct q6voice_session *cvp, const struct q6voice_fmt *rx);
int q6cvp_topology_commit(struct q6voice_session *cvp);
int q6cvp_enable(struct q6voice_session *cvp, bool enable);

#endif /* _Q6_CVP_H */
