#ifndef BESM_COMMON_H
#define BESM_COMMON_H

#include <stdint.h>
#include <time.h>
#include <signal.h>
#include <pthread.h>

#define BESM_MAX_CORES        128

#define BESM_MAX_CHILDREN     (BESM_MAX_CORES + 8)

#define BESM_MAX_RESTARTS     10

#define BESM_SHM_NAME          "/besm_shared_state"

typedef enum {
    ROLE_CONTROLLER = 0,
    ROLE_REGULATOR  = 1
} besm_role_t;

typedef enum {
    POLICY_POWERSAVE   = 0,
    POLICY_BALANCED    = 1,
    POLICY_PERFORMANCE = 2
} besm_policy_t;

typedef struct {
    unsigned long   freq_khz;
    unsigned int    temp_c;
    unsigned int    load_percent;
    unsigned int    pstate_active;
    uint64_t        aperf;
    uint64_t        mperf;
    uint64_t        tsc;
    unsigned int    msr_available;
    time_t          updated_at;
} core_stat_t;

typedef struct {
    pthread_mutex_t         lock;
    int                     num_cores;
    volatile sig_atomic_t   running;
    volatile int            policy;
    core_stat_t             cores[BESM_MAX_CORES];
} besm_shared_state_t;

#endif
