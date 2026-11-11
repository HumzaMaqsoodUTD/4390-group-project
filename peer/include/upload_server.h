#ifndef UPLOAD_SERVER_H
#define UPLOAD_SERVER_H

#include <pthread.h>
#include <semaphore.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>

typedef struct {
    int listener_fd;
    uint16_t port;
    char shared_dir[4096];
    pthread_t thread;
    sem_t worker_slots;
    atomic_int stopping;
} upload_server_t;

int upload_server_start(upload_server_t *server, uint16_t port,
                        const char *shared_dir, char *error, size_t error_size);
void upload_server_stop(upload_server_t *server);

#endif
