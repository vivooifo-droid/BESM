#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "common.h"
#include "ipc_shared.h"
#include "energy_supervisor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <poll.h>
#include <syslog.h>
#include <time.h>
#include <errno.h>

#define MAIN_LOOP_POLL_TIMEOUT_MS   2000

static void daemonize(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "daemonize: первый fork() не удался: %s\n", strerror(errno));
        exit(EXIT_FAILURE);
    }
    if (pid > 0) {
        _exit(EXIT_SUCCESS);
    }

    if (setsid() < 0) {
        exit(EXIT_FAILURE);
    }

    signal(SIGHUP, SIG_IGN);

    pid = fork();
    if (pid < 0) {
        exit(EXIT_FAILURE);
    }
    if (pid > 0) {
        _exit(EXIT_SUCCESS);
    }

    umask(027);
    if (chdir("/") != 0) {

    }

    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO) {
            close(fd);
        }
    }
}

static void log_aggregate_summary(besm_shared_state_t *shm)
{
    if (ipc_shared_lock(shm) != 0) {
        return;
    }

    unsigned long total_freq = 0;
    unsigned int  max_temp   = 0;
    unsigned int  avg_load   = 0;
    int           n          = shm->num_cores;

    for (int i = 0; i < n; i++) {
        total_freq += shm->cores[i].freq_khz;
        if (shm->cores[i].temp_c > max_temp) {
            max_temp = shm->cores[i].temp_c;
        }
        avg_load += shm->cores[i].load_percent;
    }
    if (n > 0) {
        avg_load /= (unsigned int)n;
    }

    ipc_shared_unlock(shm);

    syslog(LOG_INFO,
           "besm: сводка кластера: ядер=%d, ср.частота=%lu МГц, "
           "макс.темп=%u°C, ср.загрузка=%u%%, детей=%d",
           n, n ? (total_freq / (unsigned long)n / 1000) : 0,
           max_temp, avg_load, supervisor_child_count());
}

int main(int argc, char *argv[])
{
    int foreground = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--foreground") == 0 || strcmp(argv[i], "-f") == 0) {
            foreground = 1;
        }
    }

    openlog("besm", LOG_PID | (foreground ? LOG_PERROR : 0), LOG_DAEMON);
    syslog(LOG_INFO, "B1ackOS BESM: запуск (%s режим)",
           foreground ? "foreground" : "daemon");

    if (!foreground) {
        daemonize();

        closelog();
        openlog("besm", LOG_PID, LOG_DAEMON);
    }

    besm_shared_state_t *shm = ipc_shared_create();
    if (shm == NULL) {
        syslog(LOG_CRIT, "Не удалось инициализировать разделяемую память, выход");
        closelog();
        return EXIT_FAILURE;
    }

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGHUP);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGINT);

    if (sigprocmask(SIG_BLOCK, &mask, NULL) != 0) {
        syslog(LOG_CRIT, "sigprocmask() не удался: %m");
        ipc_shared_destroy(shm);
        closelog();
        return EXIT_FAILURE;
    }

    int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if (sfd < 0) {
        syslog(LOG_CRIT, "signalfd() не удался: %m");
        ipc_shared_destroy(shm);
        closelog();
        return EXIT_FAILURE;
    }

    supervisor_init();

    long n_cores_long = sysconf(_SC_NPROCESSORS_ONLN);
    int num_cores = (n_cores_long > 0) ? (int)n_cores_long : 1;
    if (num_cores > BESM_MAX_CORES) {
        num_cores = BESM_MAX_CORES;
    }
    syslog(LOG_INFO, "Обнаружено логических ядер CPU: %d", num_cores);

    for (int core = 0; core < num_cores; core++) {
        if (supervisor_spawn(ROLE_CONTROLLER, core, shm) < 0) {
            syslog(LOG_WARNING, "Не удалось запустить контроллер для ядра %d", core);
        }
    }
    if (supervisor_spawn(ROLE_REGULATOR, -1, shm) < 0) {
        syslog(LOG_ERR, "Не удалось запустить процесс-регулятор");
    }

    struct pollfd pfd = { .fd = sfd, .events = POLLIN, .revents = 0 };

    while (shm->running) {
        int ret = poll(&pfd, 1, MAIN_LOOP_POLL_TIMEOUT_MS);

        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            syslog(LOG_ERR, "poll() ошибка: %m");
            break;
        }

        if (ret == 0) {

            log_aggregate_summary(shm);
            continue;
        }

        if (pfd.revents & POLLIN) {
            struct signalfd_siginfo si;
            ssize_t r;
            while ((r = read(sfd, &si, sizeof(si))) == sizeof(si)) {
                switch (si.ssi_signo) {
                case SIGCHLD:
                    supervisor_reap_and_restart(shm);
                    break;

                case SIGTERM:
                case SIGINT:
                    syslog(LOG_INFO, "Получен сигнал завершения (%d), останавливаемся",
                           si.ssi_signo);
                    shm->running = 0;
                    break;

                case SIGHUP:

                    syslog(LOG_INFO, "SIGHUP: сброс энергополитики на POLICY_BALANCED");
                    if (ipc_shared_lock(shm) == 0) {
                        shm->policy = POLICY_BALANCED;
                        ipc_shared_unlock(shm);
                    }
                    break;

                default:
                    break;
                }
            }
            if (r < 0 && errno != EAGAIN) {
                syslog(LOG_WARNING, "signalfd read() ошибка: %m");
            }
        }
    }

    syslog(LOG_INFO, "Останавливаем дочерние процессы...");
    supervisor_terminate_all(SIGTERM);
    supervisor_wait_all();

    ipc_shared_destroy(shm);
    close(sfd);

    syslog(LOG_INFO, "B1ackOS BESM: остановлен");
    closelog();
    return EXIT_SUCCESS;
}
