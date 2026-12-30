/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _Q6_PCM_ROUTING_H
#define _Q6_PCM_ROUTING_H

int q6routing_stream_open(int fedai_id, int perf_mode,
			   int stream_id, int stream_type);
void q6routing_stream_close(int fedai_id, int stream_type);

struct snd_soc_pcm_runtime;
int q6routing_add_app_type_ctls(struct snd_soc_pcm_runtime *rtd);
int q6routing_port_acdb(int port_id);

#endif /*_Q6_PCM_ROUTING_H */
