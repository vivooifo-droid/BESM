#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "energy_supervisor.h"
#include "x86_monitor.h"
#include "cpufreq_governor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sched.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <syslog.h>
#include <time.h>
#include <errno.h>

typedef struct {
    pid_t        pid;
    besm_role_t  role;
    int          core_id;
    int          restarts;
    time_t       last_start;
    int          active;
} besm_child_t;

static besm_child_t g_children[BESM_MAX_CHILDREN];
static int          g_num_children = 0;

static volatile sig_atomic_t g_child_stop = 0;

static void child_sigterm_handler(int signo)
{
    (void)signo;
    g_child_stop = 1;
}

void supervisor_init(void)
{
    memset(g_children, 0, sizeof(g_children));
    g_num_children = 0;
}

int supervisor_child_count(void)
{
    int count = 0;
    for (int i = 0; i < g_num_children; i++) {
        if (g_children[i].active) {
            count++;
        }
    }
    return count;
}

static void child_process_bootstrap(besm_role_t role, int core_id,
                                     besm_shared_state_t *shm)
{

    sigset_t empty_mask;
    sigemptyset(&empty_mask);
    sigprocmask(SIG_SETMASK, &empty_mask, NULL);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = child_sigterm_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGHUP, SIG_IGN);

    char proc_name[16];
    if (role == ROLE_CONTROLLER) {
        snprintf(proc_name, sizeof(proc_name), "besm-ctl%d", core_id);
    } else {
        snprintf(proc_name, sizeof(proc_name), "besm-reg");
    }
    prctl(PR_SET_NAME, proc_name, 0, 0, 0);

    switch (role) {
    case ROLE_CONTROLLER:

        errno = 0;
        if (nice(10) == -1 && errno != 0) {
            syslog(LOG_WARNING, "besm-ctl%d: nice() failed: %m", core_id);
        }
        x86_monitor_run(core_id, shm, &g_child_stop);
        break;

    case ROLE_REGULATOR: {

        struct sched_param sp;
        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = 10;
        if (sched_setscheduler(0, SCHED_RR, &sp) != 0) {
            syslog(LOG_WARNING,
                   "besm-reg: sched_setscheduler(SCHED_RR) недоступен (%m), "
                   "остаёмся на SCHED_OTHER");
        }
        cpufreq_governor_run(shm, &g_child_stop);
        break;
    }
    }

    _exit(0);
}

pid_t supervisor_spawn(besm_role_t role, int core_id, besm_shared_state_t *shm)
{
    if (g_num_children >= BESM_MAX_CHILDREN) {
        syslog(LOG_ERR, "supervisor_spawn: таблица дочерних процессов переполнена");
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        syslog(LOG_ERR, "supervisor_spawn: fork() failed: %m");
        return -1;
    }

    if (pid == 0) {

        child_process_bootstrap(role, core_id, shm);

        _exit(1);
    }

    for (int i = 0; i < g_num_children; i++) {
        if (!g_children[i].active) {
            g_children[i] = (besm_child_t){
                .pid = pid, .role = role, .core_id = core_id,
                .restarts = 0, .last_start = time(NULL), .active = 1
            };
            syslog(LOG_INFO, "supervisor: запущен pid=%d role=%d core=%d",
                   pid, role, core_id);
            return pid;
        }
    }

    g_children[g_num_children++] = (besm_child_t){
        .pid = pid, .role = role, .core_id = core_id,
        .restarts = 0, .last_start = time(NULL), .active = 1
    };
    syslog(LOG_INFO, "supervisor: запущен pid=%d role=%d core=%d", pid, role, core_id);
    return pid;
}

static int find_child_index(pid_t pid)
{
    for (int i = 0; i < g_num_children; i++) {
        if (g_children[i].active && g_children[i].pid == pid) {
            return i;
        }
    }
    return -1;
}

void supervisor_reap_and_restart(besm_shared_state_t *shm)
{
    int status;
    pid_t pid;

    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        int idx = find_child_index(pid);
        if (idx < 0) {
            continue;
        }

        besm_role_t role    = g_children[idx].role;
        int         core_id = g_children[idx].core_id;
        int         restarts = g_children[idx].restarts;

        if (WIFEXITED(status)) {
            syslog(LOG_INFO, "supervisor: pid=%d role=%d core=%d завершился, код=%d",
                   pid, role, core_id, WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            syslog(LOG_WARNING, "supervisor: pid=%d role=%d core=%d убит сигналом %d",
                   pid, role, core_id, WTERMSIG(status));
        }

        g_children[idx].active = 0;

        if (!shm->running) {

            continue;
        }

        if (restarts >= BESM_MAX_RESTARTS) {
            syslog(LOG_ERR,
                   "supervisor: role=%d core=%d превысил лимит перезапусков (%d), "
                   "оставляем выключенным", role, core_id, restarts);
            continue;
        }

        pid_t new_pid = supervisor_spawn(role, core_id, shm);
        if (new_pid > 0) {
            int new_idx = find_child_index(new_pid);
            if (new_idx >= 0) {
                g_children[new_idx].restarts = restarts + 1;
            }
        }
    }
}

void supervisor_terminate_all(int sig)
{
    for (int i = 0; i < g_num_children; i++) {
        if (g_children[i].active) {
            kill(g_children[i].pid, sig);
        }
    }
}

void supervisor_wait_all(void)
{
    for (int i = 0; i < g_num_children; i++) {
        if (g_children[i].active) {
            int status;
            waitpid(g_children[i].pid, &status, 0);
            g_children[i].active = 0;
        }
    }
}
