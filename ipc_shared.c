#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "ipc_shared.h"

#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <syslog.h>

besm_shared_state_t *ipc_shared_create(void)
{

    shm_unlink(BESM_SHM_NAME);

    int fd = shm_open(BESM_SHM_NAME, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0) {
        syslog(LOG_ERR, "ipc_shared_create: shm_open() failed: %m");
        return NULL;
    }

    if (ftruncate(fd, sizeof(besm_shared_state_t)) != 0) {
        syslog(LOG_ERR, "ipc_shared_create: ftruncate() failed: %m");
        close(fd);
        shm_unlink(BESM_SHM_NAME);
        return NULL;
    }

    void *addr = mmap(NULL, sizeof(besm_shared_state_t),
                       PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);

    if (addr == MAP_FAILED) {
        syslog(LOG_ERR, "ipc_shared_create: mmap() failed: %m");
        shm_unlink(BESM_SHM_NAME);
        return NULL;
    }

    besm_shared_state_t *state = (besm_shared_state_t *)addr;
    memset(state, 0, sizeof(*state));

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);

    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    if (pthread_mutex_init(&state->lock, &attr) != 0) {
        syslog(LOG_ERR, "ipc_shared_create: pthread_mutex_init failed: %m");
        pthread_mutexattr_destroy(&attr);
        munmap(state, sizeof(*state));
        shm_unlink(BESM_SHM_NAME);
        return NULL;
    }
    pthread_mutexattr_destroy(&attr);

    state->running = 1;
    state->policy  = POLICY_BALANCED;

    return state;
}

besm_shared_state_t *ipc_shared_attach(void)
{
    int fd = shm_open(BESM_SHM_NAME, O_RDWR, 0600);
    if (fd < 0) {
        syslog(LOG_ERR, "ipc_shared_attach: shm_open() failed: %m");
        return NULL;
    }

    void *addr = mmap(NULL, sizeof(besm_shared_state_t),
                       PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);

    if (addr == MAP_FAILED) {
        syslog(LOG_ERR, "ipc_shared_attach: mmap() failed: %m");
        return NULL;
    }

    return (besm_shared_state_t *)addr;
}

void ipc_shared_detach(besm_shared_state_t *state)
{
    if (state != NULL) {
        munmap(state, sizeof(*state));
    }
}

void ipc_shared_destroy(besm_shared_state_t *state)
{
    ipc_shared_detach(state);
    shm_unlink(BESM_SHM_NAME);
}

int ipc_shared_lock(besm_shared_state_t *state)
{
    int rc = pthread_mutex_lock(&state->lock);
    if (rc == EOWNERDEAD) {

        rc = pthread_mutex_consistent(&state->lock);
        if (rc != 0) {
            syslog(LOG_ERR, "ipc_shared_lock: pthread_mutex_consistent failed: %s",
                   strerror(rc));
        } else {
            rc = 0;
        }
    } else if (rc == ENOTRECOVERABLE) {
        syslog(LOG_CRIT, "ipc_shared_lock: mutex is not recoverable, shared state lost");
    }
    return rc;
}

void ipc_shared_unlock(besm_shared_state_t *state)
{
    pthread_mutex_unlock(&state->lock);
}
