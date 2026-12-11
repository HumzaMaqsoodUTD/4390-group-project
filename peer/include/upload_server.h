#ifndef UPLOAD_SERVER_H
#define UPLOAD_SERVER_H

#include <pthread.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>

typedef struct {
    int listener_fd;
    uint16_t port;
    char shared_dir[4096];
    pthread_t thread;
    pthread_mutex_t workers_mutex;
    pthread_cond_t workers_finished;
    unsigned active_workers;
    unsigned worker_limit;
    atomic_int stopping;
} upload_server_t;

int upload_server_start(upload_server_t *server, uint16_t port,
                        const char *shared_dir, unsigned worker_limit, char *error, size_t error_size);
void upload_server_stop(upload_server_t *server);

#endif
