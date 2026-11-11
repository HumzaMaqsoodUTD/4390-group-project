#include "tracker_client.h"
#include "peer_utils.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static const unsigned char *find_bytes(const unsigned char *haystack, size_t haystack_length,
                                       const char *needle) {
    size_t needle_length = strlen(needle);
    size_t i;
    if (needle_length == 0 || needle_length > haystack_length) {
        return NULL;
    }
    for (i = 0; i + needle_length <= haystack_length; i++) {
        if (memcmp(haystack + i, needle, needle_length) == 0) {
            return haystack + i;
        }
    }
    return NULL;
}

int tracker_send_command(const peer_config_t *config, const char *command,
                         char **response_out, size_t *response_length,
                         char *local_ip, size_t local_ip_size,
                         char *error, size_t error_size) {
    char *response;
    size_t capacity = 4096;
    size_t used = 0;
    int fd = connect_tcp(config->tracker_host, config->tracker_port, error, error_size);
    if (fd < 0) {
        return -1;
    }
    if (local_ip != NULL && local_ip_size > 0 &&
        local_ipv4_for_socket(fd, local_ip, local_ip_size) != 0) {
        snprintf(error, error_size, "cannot determine routed local IPv4 address: %s",
                 strerror(errno));
        close(fd);
        return -1;
    }
    if (send_all(fd, command, strlen(command)) != 0) {
        snprintf(error, error_size, "tracker send failed: %s", strerror(errno));
        close(fd);
        return -1;
    }
    (void)shutdown(fd, SHUT_WR);
    response = malloc(capacity + 1U);
    if (response == NULL) {
        snprintf(error, error_size, "out of memory receiving tracker response");
        close(fd);
        return -1;
    }
    for (;;) {
        ssize_t received;
        if (used == capacity) {
            char *larger;
            if (capacity >= TRACKER_MAX_RESPONSE) {
                snprintf(error, error_size, "tracker response exceeds %u bytes",
                         TRACKER_MAX_RESPONSE);
                free(response);
                close(fd);
                return -1;
            }
            capacity *= 2U;
            if (capacity > TRACKER_MAX_RESPONSE) {
                capacity = TRACKER_MAX_RESPONSE;
            }
            larger = realloc(response, capacity + 1U);
            if (larger == NULL) {
                snprintf(error, error_size, "out of memory receiving tracker response");
                free(response);
                close(fd);
                return -1;
            }
            response = larger;
        }
        received = recv(fd, response + used, capacity - used, 0);
        if (received < 0 && errno == EINTR) {
            continue;
        }
        if (received < 0) {
            snprintf(error, error_size, "tracker receive failed or timed out: %s",
                     strerror(errno));
            free(response);
            close(fd);
            return -1;
        }
        if (received == 0) {
            break;
        }
        used += (size_t)received;
    }
    close(fd);
    if (used == 0) {
        snprintf(error, error_size, "tracker closed without a response");
        free(response);
        return -1;
    }
    response[used] = '\0';
    *response_out = response;
    *response_length = used;
    return 0;
}

int tracker_list(const peer_config_t *config, char *error, size_t error_size) {
    char *response = NULL;
    size_t length = 0;
    if (tracker_send_command(config, "<REQ LIST>\n", &response, &length,
                             NULL, 0, error, error_size) != 0) {
        return -1;
    }
    if (length < strlen("<REP LIST 0>\n<REP LIST END>\n") ||
        strncmp(response, "<REP LIST ", strlen("<REP LIST ")) != 0 ||
        find_bytes((unsigned char *)response, length, "<REP LIST END>\n") == NULL) {
        snprintf(error, error_size, "malformed LIST response");
        free(response);
        return -1;
    }
    fwrite(response, 1, length, stdout);
    if (response[length - 1] != '\n') {
        putchar('\n');
    }
    free(response);
    return 0;
}

static int atomic_cache_write(const peer_config_t *config, const char *name,
                              const unsigned char *body, size_t body_length,
                              char *error, size_t error_size) {
    char final_path[PATH_MAX];
    char temp_name[512];
    char temp_path[PATH_MAX];
    int fd;
    size_t written = 0;
    if (snprintf(temp_name, sizeof(temp_name), ".%s.%ld.tmp", name,
                 (long)getpid()) >= (int)sizeof(temp_name) ||
        join_path(final_path, sizeof(final_path), config->cache_dir, name) != 0 ||
        join_path(temp_path, sizeof(temp_path), config->cache_dir, temp_name) != 0) {
        snprintf(error, error_size, "cache path is too long");
        return -1;
    }
    fd = open(temp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        snprintf(error, error_size, "cannot create cache temporary file: %s",
                 strerror(errno));
        return -1;
    }
    while (written < body_length) {
        ssize_t count = write(fd, body + written, body_length - written);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            snprintf(error, error_size, "cannot write cache file: %s", strerror(errno));
            close(fd);
            unlink(temp_path);
            return -1;
        }
        written += (size_t)count;
    }
    if (fsync(fd) != 0) {
        snprintf(error, error_size, "cannot sync cache file: %s", strerror(errno));
        close(fd);
        unlink(temp_path);
        return -1;
    }
    if (close(fd) != 0 || rename(temp_path, final_path) != 0) {
        snprintf(error, error_size, "cannot commit cache file: %s", strerror(errno));
        unlink(temp_path);
        return -1;
    }
    printf("cached verified tracker metadata: %s (%zu bytes)\n", final_path, body_length);
    return 0;
}

int tracker_get_and_cache(const peer_config_t *config, const char *track_name,
                          char *error, size_t error_size) {
    static const char begin[] = "<REP GET BEGIN>\n";
    static const char end_prefix[] = "<REP GET END ";
    char command[512];
    char *response = NULL;
    size_t length = 0;
    const unsigned char *marker;
    const unsigned char *body;
    size_t body_length;
    char expected[33];
    char actual[33];
    size_t i;

    if (!is_safe_basename(track_name) || strlen(track_name) < 7 ||
        strcmp(track_name + strlen(track_name) - 6, ".track") != 0) {
        snprintf(error, error_size, "GET requires a safe filename ending in .track");
        return -1;
    }
    if (snprintf(command, sizeof(command), "<GET %s>\n", track_name) >=
        (int)sizeof(command)) {
        snprintf(error, error_size, "tracker filename is too long");
        return -1;
    }
    if (tracker_send_command(config, command, &response, &length,
                             NULL, 0, error, error_size) != 0) {
        return -1;
    }
    if (length <= strlen(begin) || memcmp(response, begin, strlen(begin)) != 0) {
        snprintf(error, error_size, "malformed GET response: missing begin frame");
        free(response);
        return -1;
    }
    body = (unsigned char *)response + strlen(begin);
    marker = find_bytes(body, length - strlen(begin), end_prefix);
    if (marker == NULL || (marker != body && marker[-1] != '\n')) {
        snprintf(error, error_size, "malformed GET response: missing end frame");
        free(response);
        return -1;
    }
    body_length = (size_t)(marker - body);
    marker += strlen(end_prefix);
    if ((size_t)(marker - (unsigned char *)response) + 33U > length) {
        snprintf(error, error_size, "malformed GET response: incomplete MD5");
        free(response);
        return -1;
    }
    for (i = 0; i < 32; i++) {
        if (!isxdigit(marker[i])) {
            snprintf(error, error_size, "malformed GET response: invalid MD5");
            free(response);
            return -1;
        }
        expected[i] = (char)tolower(marker[i]);
    }
    expected[32] = '\0';
    if (marker[32] != '>') {
        snprintf(error, error_size, "malformed GET response: invalid end frame");
        free(response);
        return -1;
    }
    md5_bytes(body, body_length, actual);
    if (strcmp(actual, expected) != 0) {
        snprintf(error, error_size, "tracker metadata MD5 mismatch: expected %s, got %s",
                 expected, actual);
        free(response);
        return -1;
    }
    if (atomic_cache_write(config, track_name, body, body_length,
                           error, error_size) != 0) {
        free(response);
        return -1;
    }
    free(response);
    return 0;
}
