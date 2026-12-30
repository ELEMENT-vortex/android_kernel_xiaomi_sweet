/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _Q6_MVM_H
#define _Q6_MVM_H

#include "q6voice.h"

struct q6voice_session;

const char *q6mvm_session_name(enum q6voice_path_type path);
struct q6voice_session *q6mvm_session_create(enum q6voice_path_type path);

int q6mvm_attach(struct q6voice_session *mvm, struct q6voice_session *cvp,
		 bool state);
/* CVD_VERSION_STRING_MAX_SIZE del 4.14: la HAL lee los 31 bytes */
#define Q6VOICE_CVD_VERSION_LEN	31
void q6mvm_cvd_version(char *version);
int q6mvm_start(struct q6voice_session *mvm, bool state);
int q6mvm_pause(struct q6voice_session *mvm);
int q6mvm_map(struct q6voice_session *mvm, u64 tabla, u32 *handle);
int q6mvm_unmap(struct q6voice_session *mvm, u32 handle);

#endif /* _Q6_MVM_H */
