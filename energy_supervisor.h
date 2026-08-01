#ifndef BESM_ENERGY_SUPERVISOR_H
#define BESM_ENERGY_SUPERVISOR_H

#include "common.h"
#include <sys/types.h>

void supervisor_init(void);

pid_t supervisor_spawn(besm_role_t role, int core_id, besm_shared_state_t *shm);

void supervisor_reap_and_restart(besm_shared_state_t *shm);

void supervisor_terminate_all(int sig);

void supervisor_wait_all(void);

int supervisor_child_count(void);

#endif
