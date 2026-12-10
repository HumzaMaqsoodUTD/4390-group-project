#include "upload_server.h"
#include "download_state.h"
#include "peer_protocol.h"
#include "peer_utils.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>


typedef struct {
    upload_server_t *server;
    int client_fd;
    char client_ip[INET_ADDRSTRLEN];
} worker_args_t;

static void send_invalid(int fd) {
    (void)send_all(fd, PEER_INVALID_REPLY, strlen(PEER_INVALID_REPLY));
}

static void worker_finished(upload_server_t *server) {
    pthread_mutex_lock(&server->workers_mutex);
    server->active_workers--;
    pthread_cond_signal(&server->workers_finished);
    pthread_mutex_unlock(&server->workers_mutex);
}

static void destroy_worker_limit(upload_server_t *server) {
    pthread_cond_destroy(&server->workers_finished);
    pthread_mutex_destroy(&server->workers_mutex);
}

static int read_open_file(int file_fd, uint64_t start, uint64_t end,
                          unsigned char buffer[PEER_MAX_CHUNK], size_t *length_out) {
    struct stat status;
    size_t wanted;
    size_t have = 0;
    if (fstat(file_fd, &status) != 0 || !S_ISREG(status.st_mode) ||
        end > (uint64_t)status.st_size) {
        return -1;
    }
    wanted = (size_t)(end - start);
    while (have < wanted) {
        ssize_t count = pread(file_fd, buffer + have, wanted - have,
                              (off_t)(start + have));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return -1;
        }
        have += (size_t)count;
    }
    *length_out = have;
    return 0;
}

static int read_chunk(int root_fd, const char *filename, uint64_t start, uint64_t end,
                      unsigned char buffer[PEER_MAX_CHUNK], size_t *length_out) {
    int file_fd = -1, downloads_fd = -1, state_fd = -1;
    char tracker_name[300], key[33], part_name[40], state_name[40];
    int status = -1;
    if (!is_safe_basename(filename) || end <= start ||
        end - start > PEER_MAX_CHUNK || start > (uint64_t)INT64_MAX) return -1;
    file_fd = openat(root_fd, filename, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (file_fd >= 0) {
        status = read_open_file(file_fd, start, end, buffer, length_out);
        close(file_fd);
        return status;
    }
    if (snprintf(tracker_name, sizeof(tracker_name), "%s.track", filename) >=
        (int)sizeof(tracker_name)) return -1;
    md5_bytes((const unsigned char *)tracker_name, strlen(tracker_name), key);
    snprintf(part_name, sizeof(part_name), "%s.part", key);
    snprintf(state_name, sizeof(state_name), "%s.state", key);
    downloads_fd = openat(root_fd, ".downloads",
                          O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (downloads_fd < 0) goto done;
    file_fd = openat(downloads_fd, part_name,
                     O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    state_fd = openat(downloads_fd, state_name,
                      O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (file_fd < 0 || state_fd < 0 ||
        !downloadRangeAvailable(state_fd, file_fd, start, end)) goto done;
    status = read_open_file(file_fd, start, end, buffer, length_out);
done:
    if (state_fd >= 0) close(state_fd);
    if (file_fd >= 0) close(file_fd);
    if (downloads_fd >= 0) close(downloads_fd);
    return status;
}

static void *upload_worker(void *opaque) {
    worker_args_t *args = opaque;
    upload_server_t *server = args->server;
    int client_fd = args->client_fd;
    char client_ip[INET_ADDRSTRLEN];
    char line[PEER_MAX_REQUEST_LINE + 1U];
    char filename[256];
    unsigned long long start_value;
    unsigned long long end_value;
    int consumed = 0;
    int root_fd = -1;
    unsigned char data[PEER_MAX_CHUNK];
    size_t data_length = 0;
    char header[64];
    int header_length;
    strcpy(client_ip, args->client_ip);
    free(args);

    (void)set_socket_timeouts(client_fd, 5);
    if (recv_line_limited(client_fd, line, sizeof(line)) <= 0 ||
        sscanf(line, "<GET %255s %llu %llu>%n", filename,
               &start_value, &end_value, &consumed) != 3 ||
        line[consumed] != '\n' || line[consumed + 1] != '\0') {
        send_invalid(client_fd);
        goto done;
    }
    root_fd = open(server->shared_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root_fd < 0 ||
        read_chunk(root_fd, filename, (uint64_t)start_value, (uint64_t)end_value,
                   data, &data_length) != 0) {
        send_invalid(client_fd);
        goto done;
    }
    header_length = snprintf(header, sizeof(header), PEER_DATA_FORMAT, data_length);
    if (header_length < 0 || (size_t)header_length >= sizeof(header) ||
        send_all(client_fd, header, (size_t)header_length) != 0 ||
        send_all(client_fd, data, data_length) != 0) {
        goto done;
    }
    printf("upload served client=%s file=%s range=[%llu,%llu) bytes=%zu\n",
           client_ip, filename, start_value, end_value, data_length);
    fflush(stdout);

done:
    if (root_fd >= 0) {
        close(root_fd);
    }
    close(client_fd);
    worker_finished(server);
    return NULL;
}

static void *accept_loop(void *opaque) {
    upload_server_t *server = opaque;
    while (!atomic_load(&server->stopping)) {
        struct sockaddr_in client_address;
        socklen_t client_length = sizeof(client_address);
        int client_fd = accept(server->listener_fd, (struct sockaddr *)&client_address,
                               &client_length);
        worker_args_t *args;
        pthread_t worker;
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (atomic_load(&server->stopping) || errno == EBADF || errno == EINVAL) {
                break;
            }
            perror("upload accept");
            continue;
        }
        pthread_mutex_lock(&server->workers_mutex);
        if (server->active_workers >= server->worker_limit) {
            pthread_mutex_unlock(&server->workers_mutex);
            send_invalid(client_fd);
            close(client_fd);
            continue;
        }
        server->active_workers++;
        pthread_mutex_unlock(&server->workers_mutex);
        args = calloc(1, sizeof(*args));
        if (args == NULL) {
            worker_finished(server);
            close(client_fd);
            continue;
        }
        args->server = server;
        args->client_fd = client_fd;
        if (inet_ntop(AF_INET, &client_address.sin_addr, args->client_ip,
                      sizeof(args->client_ip)) == NULL) {
            strcpy(args->client_ip, "unknown");
        }
        if (pthread_create(&worker, NULL, upload_worker, args) != 0) {
            worker_finished(server);
            close(client_fd);
            free(args);
            continue;
        }
        pthread_detach(worker);
    }
    return NULL;
}

int upload_server_start(upload_server_t *server, uint16_t port,
                        const char *shared_dir, unsigned worker_limit, char *error, size_t error_size) {
    struct sockaddr_in address;
    int enabled = 1;
    memset(server, 0, sizeof(*server));
    atomic_init(&server->stopping, 0);
    server->listener_fd = -1;
    if (strlen(shared_dir) >= sizeof(server->shared_dir)) {
        snprintf(error, error_size, "shared directory path is too long");
        return -1;
    }
    strcpy(server->shared_dir, shared_dir);
    server->port = port;
    server->worker_limit = worker_limit;
    if (pthread_mutex_init(&server->workers_mutex, NULL) != 0) {
        snprintf(error, error_size, "cannot initialize worker limit");
        return -1;
    }
    if (pthread_cond_init(&server->workers_finished, NULL) != 0) {
        pthread_mutex_destroy(&server->workers_mutex);
        snprintf(error, error_size, "cannot initialize worker condition");
        return -1;
    }
    server->listener_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listener_fd < 0) {
        snprintf(error, error_size, "cannot create upload socket: %s", strerror(errno));
        destroy_worker_limit(server);
        return -1;
    }
    (void)setsockopt(server->listener_fd, SOL_SOCKET, SO_REUSEADDR,
                     &enabled, sizeof(enabled));
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);
    if (bind(server->listener_fd, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        listen(server->listener_fd, (int)server->worker_limit) != 0) {
        snprintf(error, error_size, "cannot bind upload listener on port %u: %s",
                 (unsigned)port, strerror(errno));
        close(server->listener_fd);
        destroy_worker_limit(server);
        return -1;
    }
    if (pthread_create(&server->thread, NULL, accept_loop, server) != 0) {
        snprintf(error, error_size, "cannot start upload listener thread");
        close(server->listener_fd);
        destroy_worker_limit(server);
        return -1;
    }
    printf("upload listener ready port=%u shared_dir=%s max_workers=%u\n",
           (unsigned)port, shared_dir, server->worker_limit);
    fflush(stdout);
    return 0;
}

void upload_server_stop(upload_server_t *server) {
    if (server->listener_fd < 0) {
        return;
    }
    atomic_store(&server->stopping, 1);
    shutdown(server->listener_fd, SHUT_RDWR);
    close(server->listener_fd);
    pthread_join(server->thread, NULL);
    server->listener_fd = -1;
    pthread_mutex_lock(&server->workers_mutex);
    while (server->active_workers != 0) {
        pthread_cond_wait(&server->workers_finished, &server->workers_mutex);
    }
    pthread_mutex_unlock(&server->workers_mutex);
    destroy_worker_limit(server);
}
