#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "cpufreq_governor.h"
#include "ipc_shared.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <syslog.h>

#define BESM_TEMP_HOT_C          85u
#define BESM_TEMP_WARM_C         75u
#define BESM_LOAD_HIGH_PERCENT   80u

#define REGULATOR_INTERVAL_MS    1500

typedef struct {
    unsigned long min_khz;
    unsigned long max_khz;
    int           valid;
} freq_limits_t;

static freq_limits_t g_limits[BESM_MAX_CORES];

static int read_sysfs_ulong(const char *path, unsigned long *out)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return -1;
    }
    int ok = (fscanf(f, "%lu", out) == 1);
    fclose(f);
    return ok ? 0 : -1;
}

static int write_sysfs_string(int core_id, const char *file, const char *value)
{
    char path[128];
    snprintf(path, sizeof(path),
             "/sys/devices/system/cpu/cpu%d/cpufreq/%s", core_id, file);

    FILE *f = fopen(path, "w");
    if (!f) {

        return -1;
    }
    int ok = (fprintf(f, "%s", value) > 0);
    fclose(f);
    return ok ? 0 : -1;
}

static void load_freq_limits(int core_id)
{
    if (g_limits[core_id].valid) {
        return;
    }
    char path_min[128], path_max[128];
    snprintf(path_min, sizeof(path_min),
             "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_min_freq", core_id);
    snprintf(path_max, sizeof(path_max),
             "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", core_id);

    unsigned long min_khz = 0, max_khz = 0;
    if (read_sysfs_ulong(path_min, &min_khz) == 0 &&
        read_sysfs_ulong(path_max, &max_khz) == 0 && max_khz > min_khz) {
        g_limits[core_id].min_khz = min_khz;
        g_limits[core_id].max_khz = max_khz;
        g_limits[core_id].valid   = 1;
    }
}

static void apply_policy_to_core(int core_id, const core_stat_t *stat)
{
    load_freq_limits(core_id);

    const char *governor;
    unsigned long max_freq_khz = 0;

    if (stat->temp_c >= BESM_TEMP_HOT_C) {
        governor = "powersave";
        if (g_limits[core_id].valid) {

            unsigned long range = g_limits[core_id].max_khz - g_limits[core_id].min_khz;
            max_freq_khz = g_limits[core_id].min_khz + range / 3;
        }
    } else if (stat->temp_c >= BESM_TEMP_WARM_C) {
        governor = "schedutil";
        if (g_limits[core_id].valid) {
            unsigned long range = g_limits[core_id].max_khz - g_limits[core_id].min_khz;
            max_freq_khz = g_limits[core_id].min_khz + (range * 2) / 3;
        }
    } else if (stat->load_percent >= BESM_LOAD_HIGH_PERCENT) {
        governor = "performance";
        if (g_limits[core_id].valid) {
            max_freq_khz = g_limits[core_id].max_khz;
        }
    } else {
        governor = "schedutil";
    }

    write_sysfs_string(core_id, "scaling_governor", governor);
    if (max_freq_khz > 0) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%lu", max_freq_khz);
        write_sysfs_string(core_id, "scaling_max_freq", buf);
    }
}

void cpufreq_governor_run(besm_shared_state_t *shm,
                           volatile sig_atomic_t *stop_flag)
{
    syslog(LOG_INFO, "besm-regulator: запущен, pid=%d", getpid());
    memset(g_limits, 0, sizeof(g_limits));

    struct timespec interval = {
        .tv_sec  = REGULATOR_INTERVAL_MS / 1000,
        .tv_nsec = (REGULATOR_INTERVAL_MS % 1000) * 1000000L
    };

    while (!(*stop_flag) && shm->running) {
        int num_cores = 0;
        core_stat_t snapshot[BESM_MAX_CORES];

        if (ipc_shared_lock(shm) == 0) {
            num_cores = shm->num_cores;
            if (num_cores > BESM_MAX_CORES) {
                num_cores = BESM_MAX_CORES;
            }
            memcpy(snapshot, shm->cores, sizeof(core_stat_t) * (size_t)num_cores);
            ipc_shared_unlock(shm);
        }

        time_t now = time(NULL);
        for (int i = 0; i < num_cores; i++) {

            if (snapshot[i].updated_at == 0 ||
                (now - snapshot[i].updated_at) > 5) {
                continue;
            }
            apply_policy_to_core(i, &snapshot[i]);
        }

        nanosleep(&interval, NULL);
    }

    syslog(LOG_INFO, "besm-regulator: завершение (pid=%d)", getpid());
}
