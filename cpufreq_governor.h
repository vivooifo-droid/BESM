#ifndef BESM_CPUFREQ_GOVERNOR_H
#define BESM_CPUFREQ_GOVERNOR_H

#include "common.h"

void cpufreq_governor_run(besm_shared_state_t *shm,
                           volatile sig_atomic_t *stop_flag);

#endif
