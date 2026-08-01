#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "x86_monitor.h"
#include "ipc_shared.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <syslog.h>
#include <stdint.h>

#define MSR_IA32_APERF                0x000000E8
#define MSR_IA32_MPERF                0x000000E7
#define MSR_IA32_THERM_STATUS         0x0000019C
#define MSR_IA32_TEMPERATURE_TARGET   0x000001A2

#define MONITOR_INTERVAL_MS   1000

static inline uint64_t read_tsc(void)
{
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static inline uint64_t read_tscp(uint32_t *aux_out)
{
    uint32_t lo, hi, aux;
    __asm__ __volatile__("rdtscp" : "=a"(lo), "=d"(hi), "=c"(aux));
    if (aux_out) {
        *aux_out = aux;
    }
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static int msr_open(int core_id)
{
    char path[64];
    snprintf(path, sizeof(path), "/dev/cpu/%d/msr", core_id);
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        syslog(LOG_WARNING,
               "x86_monitor[core %d]: не удалось открыть %s (%m). "
               "Проверьте, что выполнен 'modprobe msr' и процесс запущен от root. "
               "Работаем без MSR-данных.",
               core_id, path);
    }
    return fd;
}

static int msr_read(int fd, uint32_t reg, uint64_t *value)
{
    ssize_t n = pread(fd, value, sizeof(*value), (off_t)reg);
    if (n != (ssize_t)sizeof(*value)) {
        return -1;
    }
    return 0;
}

static int read_core_temp_msr(int msr_fd, unsigned int *temp_c_out)
{
    if (msr_fd < 0) {
        return -1;
    }

    uint64_t tjmax_raw, therm_raw;
    if (msr_read(msr_fd, MSR_IA32_TEMPERATURE_TARGET, &tjmax_raw) != 0) {
        return -1;
    }
    if (msr_read(msr_fd, MSR_IA32_THERM_STATUS, &therm_raw) != 0) {
        return -1;
    }

    if ((therm_raw & (1ULL << 31)) == 0) {

        return -1;
    }

    int tjmax_c          = (int)((tjmax_raw >> 16) & 0xFF);
    int digital_readout  = (int)((therm_raw >> 16) & 0x7F);

    if (tjmax_c == 0) {
        tjmax_c = 100;
    }

    int temp_c = tjmax_c - digital_readout;
    if (temp_c < 0) {
        temp_c = 0;
    }
    *temp_c_out = (unsigned int)temp_c;
    return 0;
}

static int read_scaling_cur_freq(int core_id, unsigned long *khz_out)
{
    char path[96];
    snprintf(path, sizeof(path),
             "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", core_id);

    FILE *f = fopen(path, "r");
    if (!f) {
        return -1;
    }
    int ok = (fscanf(f, "%lu", khz_out) == 1);
    fclose(f);
    return ok ? 0 : -1;
}

static int read_proc_stat_core(int core_id, unsigned long long *idle_out,
                                unsigned long long *total_out)
{
    FILE *f = fopen("/proc/stat", "r");
    if (!f) {
        return -1;
    }

    char prefix[16];
    snprintf(prefix, sizeof(prefix), "cpu%d", core_id);
    size_t prefix_len = strlen(prefix);

    char line[256];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {

        if (strncmp(line, prefix, prefix_len) == 0 &&
            (line[prefix_len] == ' ' || line[prefix_len] == '\t')) {
            unsigned long long user, nice_, system_, idle, iowait, irq, softirq, steal;
            int n = sscanf(line + prefix_len,
                            "%llu %llu %llu %llu %llu %llu %llu %llu",
                            &user, &nice_, &system_, &idle, &iowait,
                            &irq, &softirq, &steal);
            if (n >= 4) {
                unsigned long long idle_all = idle + iowait;
                unsigned long long total = user + nice_ + system_ + idle +
                                            iowait + irq + softirq + steal;
                *idle_out  = idle_all;
                *total_out = total;
                found = 1;
            }
            break;
        }
    }
    fclose(f);
    return found ? 0 : -1;
}

void x86_monitor_run(int core_id, besm_shared_state_t *shm,
                      volatile sig_atomic_t *stop_flag)
{
    syslog(LOG_INFO, "besm-controller[core=%d]: запущен, pid=%d", core_id, getpid());

    int msr_fd = msr_open(core_id);

    unsigned long long prev_idle = 0, prev_total = 0;
    int have_prev = 0;

    struct timespec interval = {
        .tv_sec  = MONITOR_INTERVAL_MS / 1000,
        .tv_nsec = (MONITOR_INTERVAL_MS % 1000) * 1000000L
    };

    while (!(*stop_flag) && shm->running) {
        core_stat_t sample;
        memset(&sample, 0, sizeof(sample));

        unsigned long khz = 0;
        if (read_scaling_cur_freq(core_id, &khz) == 0) {
            sample.freq_khz = khz;
        }

        unsigned long long idle = 0, total = 0;
        if (read_proc_stat_core(core_id, &idle, &total) == 0) {
            if (have_prev && total > prev_total) {
                unsigned long long d_total = total - prev_total;
                unsigned long long d_idle  = (idle >= prev_idle) ? (idle - prev_idle) : 0;
                unsigned long long busy = (d_idle <= d_total) ? (d_total - d_idle) : 0;
                sample.load_percent = (unsigned int)((busy * 100ULL) / d_total);
            }
            prev_idle  = idle;
            prev_total = total;
            have_prev  = 1;
        }

        uint64_t aperf = 0, mperf = 0;
        if (msr_fd >= 0 &&
            msr_read(msr_fd, MSR_IA32_APERF, &aperf) == 0 &&
            msr_read(msr_fd, MSR_IA32_MPERF, &mperf) == 0) {
            sample.aperf = aperf;
            sample.mperf = mperf;
            sample.msr_available = 1;
        }

        unsigned int temp_c = 0;
        if (read_core_temp_msr(msr_fd, &temp_c) == 0) {
            sample.temp_c = temp_c;
        }

        sample.tsc = read_tsc();

        sample.updated_at = time(NULL);

        if (ipc_shared_lock(shm) == 0) {
            if (core_id >= 0 && core_id < BESM_MAX_CORES) {
                shm->cores[core_id] = sample;
                if (core_id + 1 > shm->num_cores) {
                    shm->num_cores = core_id + 1;
                }
            }
            ipc_shared_unlock(shm);
        }

        nanosleep(&interval, NULL);
    }

    if (msr_fd >= 0) {
        close(msr_fd);
    }
    syslog(LOG_INFO, "besm-controller[core=%d]: завершение (pid=%d)", core_id, getpid());
}
