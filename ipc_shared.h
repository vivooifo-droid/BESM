#ifndef BESM_IPC_SHARED_H
#define BESM_IPC_SHARED_H

#include "common.h"

besm_shared_state_t *ipc_shared_create(void);

besm_shared_state_t *ipc_shared_attach(void);

void ipc_shared_destroy(besm_shared_state_t *state);

void ipc_shared_detach(besm_shared_state_t *state);

int  ipc_shared_lock(besm_shared_state_t *state);
void ipc_shared_unlock(besm_shared_state_t *state);

#endif
