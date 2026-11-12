#ifndef PEER_UTILS_H
#define PEER_UTILS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <pthread.h>
#include <time.h>

int monotonic_condition_init(pthread_cond_t *condition);
int monotonic_condition_wait(pthread_cond_t *condition, pthread_mutex_t *mutex,
                             const struct timespec *deadline);

int send_all(int fd, const void *buffer, size_t length);
ssize_t recv_line_limited(int fd, char *buffer, size_t capacity);
int set_socket_timeouts(int fd, int seconds);
int connect_tcp(const char *host, uint16_t port, char *error, size_t error_size);
int local_ipv4_for_socket(int fd, char *buffer, size_t capacity);
int is_safe_basename(const char *name);
int ensure_directory(const char *path, char *error, size_t error_size);
int join_path(char *output, size_t output_size, const char *directory, const char *name);
int md5_bytes(const unsigned char *data, size_t length, char output[33]);
int md5_file(const char *path, char output[33], uint64_t *size_out,
             char *error, size_t error_size);

#endif

