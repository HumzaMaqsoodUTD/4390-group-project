#include "downloader.h"
#include "peer_protocol.h"
#include "peer_utils.h"
#include "tracker_client.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DOWNLOAD_WORKERS 8U
#define DOWNLOAD_MAX_PEERS 4096U
#define DOWNLOAD_FUTURE_SKEW 300U

typedef struct {
    char host[INET_ADDRSTRLEN];
    uint16_t port;
    uint64_t start;
    uint64_t end;
    uint64_t timestamp;
} download_peer_t;

typedef struct {
    char filename[256];
    char md5[33];
    uint64_t size;
    download_peer_t *peers;
    size_t peer_count;
} download_metadata_t;

typedef struct {
    const download_metadata_t *metadata;
    unsigned max_age;
    int file_fd;
    uint64_t next_offset;
    uint64_t next_sequence;
    int failed;
    char error[512];
    pthread_mutex_t mutex;
    download_segment_callback_t segment_complete;
    void *callback_context;
} download_context_t;

static char *trim(char *text) {
    char *end;
    while (isspace((unsigned char)*text)) {
        text++;
    }
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) {
        *--end = '\0';
    }
    return text;
}

static int safe_token(const char *text) {
    const unsigned char *cursor = (const unsigned char *)text;
    if (!is_safe_basename(text) || strlen(text) > 255U) {
        return 0;
    }
    while (*cursor != '\0') {
        if (isspace(*cursor) || *cursor == '<' || *cursor == '>') {
            return 0;
        }
        cursor++;
    }
    return 1;
}

static int parse_number(const char *text, uint64_t *value) {
    const unsigned char *cursor = (const unsigned char *)text;
    unsigned long long parsed;
    char *end;
    if (*cursor == '\0') {
        return -1;
    }
    for (; *cursor != '\0'; cursor++) {
        if (!isdigit(*cursor)) {
            return -1;
        }
    }
    errno = 0;
    parsed = strtoull(text, &end, 10);
    if (errno != 0 || *end != '\0') {
        return -1;
    }
    *value = (uint64_t)parsed;
    return 0;
}

static int parse_peer(char *line, download_peer_t *peer) {
    char *fields[5];
    char *cursor = line;
    struct in_addr address;
    uint64_t port;
    size_t i;
    for (i = 0; i < 4; i++) {
        fields[i] = cursor;
        cursor = strchr(cursor, ':');
        if (cursor == NULL) {
            return -1;
        }
        *cursor++ = '\0';
    }
    fields[4] = cursor;
    if (strchr(fields[4], ':') != NULL ||
        inet_pton(AF_INET, fields[0], &address) != 1 ||
        parse_number(fields[1], &port) != 0 || port == 0 || port > 65535U ||
        parse_number(fields[2], &peer->start) != 0 ||
        parse_number(fields[3], &peer->end) != 0 ||
        parse_number(fields[4], &peer->timestamp) != 0 ||
        peer->end <= peer->start) {
        return -1;
    }
    strcpy(peer->host, fields[0]);
    peer->port = (uint16_t)port;
    return 0;
}

static int read_metadata(const char *path, download_metadata_t *metadata,
                         char *error, size_t error_size) {
    FILE *file = fopen(path, "rb");
    char *line = NULL;
    size_t capacity = 0;
    ssize_t length;
    int have_name = 0;
    int have_size = 0;
    int have_md5 = 0;
    int status = -1;
    size_t i;
    memset(metadata, 0, sizeof(*metadata));
    if (file == NULL) {
        snprintf(error, error_size, "cannot open tracker metadata: %s", strerror(errno));
        return -1;
    }
    while ((length = getline(&line, &capacity, file)) >= 0) {
        char *value;
        if ((size_t)length != strlen(line) || (size_t)length > TRACKER_MAX_RESPONSE) {
            snprintf(error, error_size, "invalid tracker metadata line");
            goto done;
        }
        value = trim(line);
        if (*value == '\0' || *value == '#') {
            continue;
        }
        if (strncmp(value, "Filename:", 9) == 0) {
            value = trim(value + 9);
            if (have_name || !safe_token(value)) {
                snprintf(error, error_size, "invalid tracker filename");
                goto done;
            }
            strcpy(metadata->filename, value);
            have_name = 1;
        } else if (strncmp(value, "Filesize:", 9) == 0) {
            value = trim(value + 9);
            if (have_size || parse_number(value, &metadata->size) != 0 ||
                metadata->size > (uint64_t)INT64_MAX) {
                snprintf(error, error_size, "invalid tracker file size");
                goto done;
            }
            have_size = 1;
        } else if (strncmp(value, "MD5:", 4) == 0) {
            value = trim(value + 4);
            if (have_md5 || strlen(value) != 32U) {
                snprintf(error, error_size, "invalid tracker file MD5");
                goto done;
            }
            for (i = 0; i < 32; i++) {
                if (!isxdigit((unsigned char)value[i])) {
                    snprintf(error, error_size, "invalid tracker file MD5");
                    goto done;
                }
                metadata->md5[i] = (char)tolower((unsigned char)value[i]);
            }
            metadata->md5[32] = '\0';
            have_md5 = 1;
        } else if (strncmp(value, "Description:", 12) == 0) {
            continue;
        } else {
            download_peer_t peer;
            download_peer_t *larger;
            if (metadata->peer_count >= DOWNLOAD_MAX_PEERS || parse_peer(value, &peer) != 0) {
                snprintf(error, error_size, "invalid tracker peer entry");
                goto done;
            }
            larger = realloc(metadata->peers,
                             (metadata->peer_count + 1U) * sizeof(*metadata->peers));
            if (larger == NULL) {
                snprintf(error, error_size, "out of memory reading tracker peers");
                goto done;
            }
            metadata->peers = larger;
            metadata->peers[metadata->peer_count++] = peer;
        }
    }
    if (ferror(file)) {
        snprintf(error, error_size, "cannot read tracker metadata: %s", strerror(errno));
        goto done;
    }
    if (!have_name || !have_size || !have_md5) {
        snprintf(error, error_size, "tracker metadata is missing filename, size, or MD5");
        goto done;
    }
    for (i = 0; i < metadata->peer_count; i++) {
        if (metadata->peers[i].end > metadata->size) {
            snprintf(error, error_size, "tracker peer range exceeds file size");
            goto done;
        }
    }
    status = 0;
done:
    free(line);
    fclose(file);
    if (status != 0) {
        free(metadata->peers);
        metadata->peers = NULL;
    }
    return status;
}

static int peer_is_fresh(const download_peer_t *peer, unsigned max_age) {
    time_t current = time(NULL);
    uint64_t now;
    if (current < 0) {
        return 0;
    }
    now = (uint64_t)current;
    if (peer->timestamp > now) {
        return peer->timestamp - now <= DOWNLOAD_FUTURE_SKEW;
    }
    return now - peer->timestamp <= max_age;
}

static int receive_chunk(const download_peer_t *peer, const char *filename,
                         uint64_t start, uint64_t end,
                         unsigned char data[PEER_MAX_CHUNK], char *error,
                         size_t error_size) {
    struct sockaddr_in address;
    char request[PEER_MAX_REQUEST_LINE + 1U];
    char header[64];
    char expected[64];
    size_t wanted = (size_t)(end - start);
    size_t received = 0;
    int fd;
    int request_length;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        snprintf(error, error_size, "cannot create peer socket: %s", strerror(errno));
        return -1;
    }
    if (set_socket_timeouts(fd, 5) != 0) {
        snprintf(error, error_size, "cannot set peer socket timeout: %s", strerror(errno));
        close(fd);
        return -1;
    }
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(peer->port);
    if (inet_pton(AF_INET, peer->host, &address.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        snprintf(error, error_size, "cannot connect to %s:%u: %s",
                 peer->host, (unsigned)peer->port, strerror(errno));
        close(fd);
        return -1;
    }
    request_length = snprintf(request, sizeof(request), PEER_GET_FORMAT, filename,
                              (unsigned long long)start, (unsigned long long)end);
    if (request_length < 0 || (size_t)request_length >= sizeof(request) ||
        send_all(fd, request, (size_t)request_length) != 0) {
        snprintf(error, error_size, "cannot send chunk request to %s:%u",
                 peer->host, (unsigned)peer->port);
        close(fd);
        return -1;
    }
    snprintf(expected, sizeof(expected), PEER_DATA_FORMAT, wanted);
    if (recv_line_limited(fd, header, sizeof(header)) <= 0 ||
        strcmp(header, expected) != 0) {
        snprintf(error, error_size, "invalid chunk response from %s:%u",
                 peer->host, (unsigned)peer->port);
        close(fd);
        return -1;
    }
    while (received < wanted) {
        ssize_t count = recv(fd, data + received, wanted - received, 0);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            snprintf(error, error_size, "incomplete chunk from %s:%u",
                     peer->host, (unsigned)peer->port);
            close(fd);
            return -1;
        }
        received += (size_t)count;
    }
    close(fd);
    return 0;
}

static int write_chunk(int fd, uint64_t start, const unsigned char *data, size_t length) {
    size_t written = 0;
    while (written < length) {
        ssize_t count = pwrite(fd, data + written, length - written,
                               (off_t)(start + written));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return -1;
        }
        written += (size_t)count;
    }
    return 0;
}

static void fail_download(download_context_t *context, const char *message) {
    pthread_mutex_lock(&context->mutex);
    if (!context->failed) {
        context->failed = 1;
        snprintf(context->error, sizeof(context->error), "%s", message);
    }
    pthread_mutex_unlock(&context->mutex);
}

static void *download_worker(void *opaque) {
    download_context_t *context = opaque;
    const download_metadata_t *metadata = context->metadata;
    for (;;) {
        uint64_t start;
        uint64_t end;
        uint64_t sequence;
        int covered = 0;
        size_t i;
        size_t attempt;
        int downloaded = 0;
        unsigned char data[PEER_MAX_CHUNK];
        char detail[256] = "no eligible peers";
        char message[512];
        pthread_mutex_lock(&context->mutex);
        if (context->failed || context->next_offset == metadata->size) {
            pthread_mutex_unlock(&context->mutex);
            break;
        }
        start = context->next_offset;
        end = metadata->size - start > PEER_MAX_CHUNK ?
              start + PEER_MAX_CHUNK : metadata->size;
        for (i = 0; i < metadata->peer_count; i++) {
            const download_peer_t *peer = &metadata->peers[i];
            if (!peer_is_fresh(peer, context->max_age)) {
                continue;
            }
            if (peer->start <= start && peer->end > start) {
                covered = 1;
            }
            if (peer->start > start && peer->start < end) {
                end = peer->start;
            }
            if (peer->end > start && peer->end < end) {
                end = peer->end;
            }
        }
        if (!covered) {
            context->failed = 1;
            snprintf(context->error, sizeof(context->error),
                     "no fresh peer covers byte %" PRIu64, start);
            pthread_mutex_unlock(&context->mutex);
            break;
        }
        sequence = context->next_sequence++;
        context->next_offset = end;
        pthread_mutex_unlock(&context->mutex);

        for (attempt = 0; attempt < metadata->peer_count * 2U; attempt++) {
            size_t index = (size_t)((sequence + attempt) % metadata->peer_count);
            const download_peer_t *peer = &metadata->peers[index];
            if (peer->start > start || peer->end < end ||
                !peer_is_fresh(peer, context->max_age)) {
                continue;
            }
            if (receive_chunk(peer, metadata->filename, start, end, data,
                              detail, sizeof(detail)) == 0) {
                downloaded = 1;
                break;
            }
        }
        if (!downloaded) {
            snprintf(message, sizeof(message),
                     "range [%" PRIu64 ",%" PRIu64 ") failed after retries: %s",
                     start, end, detail);
            fail_download(context, message);
            break;
        }
        if (write_chunk(context->file_fd, start, data, (size_t)(end - start)) != 0) {
            snprintf(message, sizeof(message), "cannot write downloaded data: %s",
                     strerror(errno));
            fail_download(context, message);
            break;
        }
        pthread_mutex_lock(&context->mutex);
        if (!context->failed && context->segment_complete != NULL &&
            context->segment_complete(context->callback_context, context->file_fd,
                                      start, end) != 0) {
            context->failed = 1;
            snprintf(context->error, sizeof(context->error),
                     "segment completion callback failed");
        }
        pthread_mutex_unlock(&context->mutex);
    }
    return NULL;
}

int download_file(const peer_config_t *config, const char *track_name,
                  download_segment_callback_t segment_complete, void *callback_context,
                  download_result_t *result, char *error, size_t error_size) {
    char track_path[PATH_MAX];
    char temp_dir[PATH_MAX];
    char temp_path[PATH_MAX];
    char final_path[PATH_MAX];
    char actual_md5[33];
    uint64_t actual_size;
    download_metadata_t metadata;
    download_context_t context;
    pthread_t workers[DOWNLOAD_WORKERS];
    size_t worker_count = 0;
    size_t i;
    int fd = -1;
    int status = -1;
    int mutex_ready = 0;
    struct stat existing;

    if (!safe_token(track_name)) {
        snprintf(error, error_size, "download requires a safe tracker filename");
        return -1;
    }
    if (tracker_get_and_cache(config, track_name, error, error_size) != 0) {
        return -1;
    }
    if (join_path(track_path, sizeof(track_path), config->cache_dir, track_name) != 0) {
        snprintf(error, error_size, "tracker cache path is too long");
        return -1;
    }
    if (read_metadata(track_path, &metadata, error, error_size) != 0) {
        return -1;
    }
    if (join_path(final_path, sizeof(final_path), config->shared_dir,
                  metadata.filename) != 0 ||
        join_path(temp_dir, sizeof(temp_dir), config->shared_dir, ".downloads") != 0 ||
        join_path(temp_path, sizeof(temp_path), temp_dir, "download-XXXXXX") != 0) {
        snprintf(error, error_size, "download path is too long");
        goto done;
    }
    if (lstat(final_path, &existing) == 0) {
        snprintf(error, error_size, "destination already exists: %s", metadata.filename);
        goto done;
    }
    if (errno != ENOENT) {
        snprintf(error, error_size, "cannot inspect destination: %s", strerror(errno));
        goto done;
    }
    if (ensure_directory(temp_dir, error, error_size) != 0) {
        goto done;
    }
    if (lstat(temp_dir, &existing) != 0 || !S_ISDIR(existing.st_mode)) {
        snprintf(error, error_size, "download staging path must be a directory");
        goto done;
    }
    fd = mkstemp(temp_path);
    if (fd < 0) {
        snprintf(error, error_size, "cannot create temporary download: %s", strerror(errno));
        goto done;
    }
    memset(&context, 0, sizeof(context));
    context.metadata = &metadata;
    context.max_age = config->update_interval * 2U;
    context.file_fd = fd;
    context.segment_complete = segment_complete;
    context.callback_context = callback_context;
    if (pthread_mutex_init(&context.mutex, NULL) != 0) {
        snprintf(error, error_size, "cannot initialize download lock");
        goto done;
    }
    mutex_ready = 1;
    if (metadata.size > 0) {
        for (i = 0; i < DOWNLOAD_WORKERS; i++) {
            if (pthread_create(&workers[i], NULL, download_worker, &context) != 0) {
                fail_download(&context, "cannot start download worker");
                break;
            }
            worker_count++;
        }
        for (i = 0; i < worker_count; i++) {
            pthread_join(workers[i], NULL);
        }
    }
    if (context.failed) {
        snprintf(error, error_size, "%s", context.error);
        goto done;
    }
    if (fsync(fd) != 0) {
        snprintf(error, error_size, "cannot sync downloaded file: %s", strerror(errno));
        goto done;
    }
    if (md5_file(temp_path, actual_md5, &actual_size, error, error_size) != 0) {
        goto done;
    }
    if (actual_size != metadata.size || strcmp(actual_md5, metadata.md5) != 0) {
        snprintf(error, error_size, "downloaded file size or MD5 does not match tracker");
        goto done;
    }
    if (link(temp_path, final_path) != 0) {
        snprintf(error, error_size, "cannot publish downloaded file: %s", strerror(errno));
        goto done;
    }
    if (result != NULL) {
        strcpy(result->filename, metadata.filename);
        result->size = metadata.size;
    }
    printf("download complete: %s (%" PRIu64 " bytes, MD5 %s)\n",
           final_path, metadata.size, actual_md5);
    status = 0;
done:
    if (mutex_ready) {
        pthread_mutex_destroy(&context.mutex);
    }
    if (fd >= 0) {
        close(fd);
        unlink(temp_path);
    }
    free(metadata.peers);
    return status;
}
