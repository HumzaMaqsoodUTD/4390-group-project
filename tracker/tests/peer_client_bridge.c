/* Test-only transport adapter. Compile Person 3's tracker_client.c with
 * -Dconnect_tcp=probe_connect_tcp so its real parser/cache can run on a local
 * socket pair when the environment forbids binding TCP listeners. */
#include "tracker_handlers.h"
#include "tracker_client.h"
#include "peer_utils.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static tracker_store_t *store;
static pthread_t worker;
static int worker_started;

static void *serve_one(void *argument) {
    int fd = *(int *)argument;
    char request[TRACKER_REQUEST_LIMIT + 1U];
    char *reply = NULL;
    size_t length = 0;
    ssize_t received;
    free(argument);
    received = recv_line_limited(fd, request, sizeof(request));
    if (received > 0 && tracker_dispatch(store, request, (size_t)received,
                                         &reply, &length) == 0) {
        (void)send_all(fd, reply, length);
    }
    tracker_reply_free(reply);
    close(fd);
    return NULL;
}

int probe_connect_tcp(const char *host, uint16_t port, char *error, size_t error_size);

int probe_connect_tcp(const char *host, uint16_t port, char *error, size_t error_size) {
    int pair[2], *argument;
    (void)host;
    (void)port;
    if (worker_started) {
        pthread_join(worker, NULL);
        worker_started = 0;
    }
    argument = malloc(sizeof(*argument));
    if (argument == NULL) return -1;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) {
        free(argument);
        snprintf(error, error_size, "cannot create test socket pair");
        return -1;
    }
    (void)set_socket_timeouts(pair[0], 5);
    (void)set_socket_timeouts(pair[1], 5);
    *argument = pair[1];
    if (pthread_create(&worker, NULL, serve_one, argument) != 0) {
        close(pair[0]); close(pair[1]); free(argument);
        snprintf(error, error_size, "cannot start test worker");
        return -1;
    }
    worker_started = 1;
    return pair[0];
}

int main(int argc, char **argv) {
    peer_config_t config = {0};
    char error[512];
    int result = 1;
    if (argc != 4 || strlen(argv[2]) >= sizeof(config.cache_dir)) return 2;
    signal(SIGPIPE, SIG_IGN);
    store = tracker_store_open(argv[1], 900);
    if (store == NULL) return 1;
    strcpy(config.cache_dir, argv[2]);
    if (tracker_list(&config, error, sizeof(error)) == 0 &&
        tracker_get_and_cache(&config, argv[3], error, sizeof(error)) == 0) result = 0;
    else fprintf(stderr, "%s\n", error);
    if (worker_started) pthread_join(worker, NULL);
    tracker_store_close(store);
    return result;
}
