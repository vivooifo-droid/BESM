#ifndef BESM_X86_MONITOR_H
#define BESM_X86_MONITOR_H

#include "common.h"

void x86_monitor_run(int core_id, besm_shared_state_t *shm,
                      volatile sig_atomic_t *stop_flag);

#endif
