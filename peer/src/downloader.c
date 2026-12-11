#include "downloader.h"
#include "download_state.h"
#include "peer_protocol.h"
#include "peer_utils.h"
#include "tracker_client.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DOWNLOAD_WORKERS 8U
#define DOWNLOAD_MAX_PEERS 4096U
#define DOWNLOAD_FUTURE_SKEW 300U
#define DOWNLOAD_NO_PROGRESS_REFRESHES 1U

static atomic_int stop_requested;
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "signal cancellation needs lock-free atomic int");

void download_request_stop(void) {
    atomic_store(&stop_requested, 1);
}

enum {
    DOWNLOAD_OK,
    DOWNLOAD_RETRYABLE,
    DOWNLOAD_FATAL
};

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
    uint64_t start;
    uint64_t end;
} completed_range_t;

typedef struct {
    const download_metadata_t *metadata;
    unsigned max_age;
    unsigned delay_ms;
    int file_fd;
    uint64_t next_offset;
    uint64_t completed_bytes;
    completed_range_t *completed;
    size_t completed_count;
    size_t completed_capacity;
    int failure;
    char error[512];
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    unsigned active_workers;
    download_state_t persistent_state;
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
        peer->end < peer->start) {
        return -1;
    }
    strcpy(peer->host, fields[0]);
    peer->port = (uint16_t)port;
    return 0;
}

static int newest_peer_first(const void *left, const void *right) {
    const download_peer_t *a = left;
    const download_peer_t *b = right;
    if (a->timestamp > b->timestamp) {
        return -1;
    }
    if (a->timestamp < b->timestamp) {
        return 1;
    }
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
        if (metadata->peers[i].start == metadata->peers[i].end && metadata->size != 0) {
            snprintf(error, error_size, "invalid empty peer range for nonempty file");
            goto done;
        }
        if (metadata->peers[i].end > metadata->size) {
            snprintf(error, error_size, "tracker peer range exceeds file size");
            goto done;
        }
    }
    if (metadata->peer_count > 1) {
        qsort(metadata->peers, metadata->peer_count, sizeof(*metadata->peers),
              newest_peer_first);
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
    ssize_t header_length = recv_line_limited(fd, header, sizeof(header));
    if (header_length <= 0 ||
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

static void fail_download(download_context_t *context, int failure, const char *message) {
    pthread_mutex_lock(&context->mutex);
    if (context->failure == DOWNLOAD_OK || failure == DOWNLOAD_FATAL) {
        context->failure = failure;
        snprintf(context->error, sizeof(context->error), "%s", message);
    }
    pthread_mutex_unlock(&context->mutex);
}

static int record_completed(download_context_t *context, uint64_t start, uint64_t end) {
    size_t first = 0;
    size_t last;
    uint64_t added = end - start;
    size_t overlap;
    for (overlap = 0; overlap < context->completed_count; overlap++) {
        uint64_t left = start > context->completed[overlap].start ?
                        start : context->completed[overlap].start;
        uint64_t right = end < context->completed[overlap].end ?
                         end : context->completed[overlap].end;
        if (left < right) added -= right - left;
    }
    while (first < context->completed_count && context->completed[first].end < start) {
        first++;
    }
    last = first;
    while (last < context->completed_count && context->completed[last].start <= end) {
        if (context->completed[last].start < start) {
            start = context->completed[last].start;
        }
        if (context->completed[last].end > end) {
            end = context->completed[last].end;
        }
        last++;
    }
    if (first == last && context->completed_count == context->completed_capacity) {
        size_t capacity = context->completed_capacity == 0 ? 8U :
                          context->completed_capacity * 2U;
        completed_range_t *larger = realloc(context->completed,
                                            capacity * sizeof(*context->completed));
        if (larger == NULL) {
            return -1;
        }
        context->completed = larger;
        context->completed_capacity = capacity;
    }
    memmove(&context->completed[first + 1U], &context->completed[last],
            (context->completed_count - last) * sizeof(*context->completed));
    context->completed[first].start = start;
    context->completed[first].end = end;
    context->completed_count = context->completed_count - (last - first) + 1U;
    context->completed_bytes += added;
    return 0;
}

/* Person 5 owns the journal format and verifies staged ranges. The scheduler
 * merges those ranges before assigning any new work. */
static int load_progress(download_context_t *context, const char *path,
                         char *error, size_t error_size) {
    download_range_t *ranges = NULL;
    size_t count = 0, i;
    const download_metadata_t *metadata = context->metadata;
    int status = loadDownloadState(&context->persistent_state, path, context->file_fd,
                                    metadata->size, metadata->md5, &ranges, &count,
                                    error, error_size);
    if (status == DOWNLOAD_STATE_RESTART_REQUIRED) {
        if (unlink(path) != 0) {
            snprintf(error, error_size, "cannot reset old download state: %s", strerror(errno));
            return -1;
        }
        status = loadDownloadState(&context->persistent_state, path, context->file_fd,
                                    metadata->size, metadata->md5, &ranges, &count,
                                    error, error_size);
        printf("restarting %s: checkpoint identity is unavailable or changed\n", metadata->filename);
        fflush(stdout);
    }
    if (status != 0) return -1;
    if (count == 0 && ftruncate(context->file_fd, 0) != 0) {
        free(ranges);
        snprintf(error, error_size, "cannot reset untrusted partial data: %s", strerror(errno));
        return -1;
    }
    for (i = 0; i < count; i++) {
        if (record_completed(context, ranges[i].start, ranges[i].end) != 0) {
            free(ranges);
            snprintf(error, error_size, "cannot restore completed download ranges");
            return -1;
        }
    }
    free(ranges);
    if (context->completed_bytes != 0) {
        printf("resuming %s: %" PRIu64 " durable bytes\n", metadata->filename, context->completed_bytes);
        fflush(stdout);
    }
    return 0;
}

/* Preserve Person 5 checkpoints created before hash-based path names. Stop
 * the old peer before upgrading; normal peer port binding enforces this. */
static int migrate_legacy_progress(const char *directory, const download_metadata_t *metadata,
                                   const char *part_path, const char *state_path,
                                   char *error, size_t error_size) {
    const char *targets[2] = {part_path, state_path};
    const char *suffixes[2] = {"part", "state"};
    size_t i;
    for (i = 0; i < 2; i++) {
        struct stat existing;
        char legacy[PATH_MAX];
        int length;
        if (lstat(targets[i], &existing) == 0) continue;
        length = snprintf(legacy, sizeof(legacy), "%s/%s.%s.%s", directory,
                           metadata->filename, metadata->md5, suffixes[i]);
        if (length < 0 || (size_t)length >= sizeof(legacy) ||
            lstat(legacy, &existing) != 0 || !S_ISREG(existing.st_mode)) continue;
        if (link(legacy, targets[i]) != 0 || unlink(legacy) != 0) {
            snprintf(error, error_size, "cannot migrate saved download: %s", strerror(errno));
            return -1;
        }
    }
    return 0;
}

static void *download_worker(void *opaque) {
    download_context_t *context = opaque;
    const download_metadata_t *metadata = context->metadata;
    for (;;) {
        uint64_t start;
        uint64_t end;
        int covered = 0;
        size_t i;
        size_t attempt;
        int downloaded = 0;
        const download_peer_t *source = NULL;
        unsigned char data[PEER_MAX_CHUNK];
        char detail[256] = "no eligible peers";
        char message[512];
        pthread_mutex_lock(&context->mutex);
        if (atomic_load(&stop_requested)) {
            context->failure = DOWNLOAD_FATAL;
            snprintf(context->error, sizeof(context->error), "download interrupted; progress saved");
        }
        if (context->failure != DOWNLOAD_OK) {
            pthread_mutex_unlock(&context->mutex);
            break;
        }
        start = context->next_offset;
        for (i = 0; i < context->completed_count; i++) {
            if (context->completed[i].start > start) {
                break;
            }
            if (context->completed[i].end > start) {
                start = context->completed[i].end;
            }
        }
        context->next_offset = start;
        if (start == metadata->size) {
            pthread_mutex_unlock(&context->mutex);
            break;
        }
        end = metadata->size - start > PEER_MAX_CHUNK ?
              start + PEER_MAX_CHUNK : metadata->size;
        if (i < context->completed_count && context->completed[i].start < end) {
            end = context->completed[i].start;
        }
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
            context->failure = DOWNLOAD_RETRYABLE;
            snprintf(context->error, sizeof(context->error),
                     "no fresh peer covers byte %" PRIu64, start);
            pthread_mutex_unlock(&context->mutex);
            break;
        }
        context->next_offset = end;
        pthread_mutex_unlock(&context->mutex);

        for (attempt = 0; attempt < metadata->peer_count * 2U; attempt++) {
            size_t index = attempt % metadata->peer_count;
            const download_peer_t *peer = &metadata->peers[index];
            if (peer->start > start || peer->end < end ||
                !peer_is_fresh(peer, context->max_age)) {
                continue;
            }
            if (receive_chunk(peer, metadata->filename, start, end, data,
                              detail, sizeof(detail)) == 0) {
                downloaded = 1;
                source = peer;
                break;
            }
        }
        if (!downloaded) {
            snprintf(message, sizeof(message),
                     "range [%" PRIu64 ",%" PRIu64 ") failed after retries: %s",
                     start, end, detail);
            fail_download(context, DOWNLOAD_RETRYABLE, message);
            break;
        }
        if (write_chunk(context->file_fd, start, data, (size_t)(end - start)) != 0) {
            snprintf(message, sizeof(message), "cannot write downloaded data: %s",
                     strerror(errno));
            fail_download(context, DOWNLOAD_FATAL, message);
            break;
        }
        pthread_mutex_lock(&context->mutex);
        if (context->failure != DOWNLOAD_FATAL &&
            markSegmentComplete(&context->persistent_state, context->file_fd, start, end) != 0) {
            context->failure = DOWNLOAD_FATAL;
            snprintf(context->error, sizeof(context->error), "cannot persist completed download range");
        }
        if (context->failure != DOWNLOAD_FATAL && record_completed(context, start, end) != 0) {
            context->failure = DOWNLOAD_FATAL;
            snprintf(context->error, sizeof(context->error), "out of memory recording completed ranges");
        }
        if (context->failure != DOWNLOAD_FATAL && context->segment_complete != NULL &&
            context->segment_complete(context->callback_context, context->file_fd,
                                      start, end) != 0) {
            context->failure = DOWNLOAD_FATAL;
            snprintf(context->error, sizeof(context->error),
                     "segment completion callback failed");
        }
        if (context->failure != DOWNLOAD_FATAL) {
            printf("download segment: %" PRIu64 " %" PRIu64 " %s %s %u\n",
                   start, end, metadata->filename, source->host, (unsigned)source->port);
            fflush(stdout);
        }
        pthread_mutex_unlock(&context->mutex);
        if (context->delay_ms != 0) {
            struct timespec pause = {
                .tv_sec = context->delay_ms / 1000U,
                .tv_nsec = (long)(context->delay_ms % 1000U) * 1000000L
            };
            while (nanosleep(&pause, &pause) != 0 && errno == EINTR &&
                   !atomic_load(&stop_requested)) {
            }
        }
    }
    pthread_mutex_lock(&context->mutex);
    context->active_workers--;
    pthread_cond_broadcast(&context->changed);
    pthread_mutex_unlock(&context->mutex);
    return NULL;
}

static int refresh_metadata(const peer_config_t *config, const char *track_name,
                            const char *track_path, const download_metadata_t *original,
                            download_metadata_t *refreshed, char *error, size_t error_size) {
    char directory[PATH_MAX], path[PATH_MAX];
    peer_config_t refresh_config = *config;
    int status = -1;
    memset(refreshed, 0, sizeof(*refreshed));
    if (join_path(directory, sizeof(directory), config->cache_dir, ".refresh-XXXXXX") != 0 ||
        mkdtemp(directory) == NULL) {
        snprintf(error, error_size, "cannot stage tracker refresh: %s", strerror(errno));
        return -1;
    }
    if (join_path(path, sizeof(path), directory, track_name) != 0) {
        rmdir(directory);
        snprintf(error, error_size, "tracker refresh path is too long");
        return -1;
    }
    strcpy(refresh_config.cache_dir, directory);
    puts("refreshing tracker metadata for unfinished download");
    fflush(stdout);
    if (tracker_get_and_cache(&refresh_config, track_name, error, error_size) != 0 ||
        read_metadata(path, refreshed, error, error_size) != 0) goto done;
    if (strcmp(refreshed->filename, original->filename) != 0 ||
        refreshed->size != original->size || strcmp(refreshed->md5, original->md5) != 0) {
        snprintf(error, error_size, "tracker file identity changed during download");
        goto done;
    }
    if (rename(path, track_path) != 0) {
        snprintf(error, error_size, "cannot replace cached tracker: %s", strerror(errno));
        goto done;
    }
    status = 0;
done:
    unlink(path);
    rmdir(directory);
    if (status != 0) {
        free(refreshed->peers);
        refreshed->peers = NULL;
    }
    return status;
}

int download_file(const peer_config_t *config, const char *track_name,
                  download_segment_callback_t segment_complete, void *callback_context,
                  download_result_t *result, char *error, size_t error_size) {
    char track_path[PATH_MAX], temp_dir[PATH_MAX], temp_path[PATH_MAX];
    char state_path[PATH_MAX], lock_path[PATH_MAX], final_path[PATH_MAX];
    char key[33], name[48], actual_md5[33];
    uint64_t actual_size;
    download_metadata_t metadata = {0};
    download_context_t context = {0};
    pthread_t workers[DOWNLOAD_WORKERS];
    unsigned no_progress_refreshes = 0;
    int fd = -1, lock_fd = -1, status = -1;
    int mutex_ready = 0, condition_ready = 0, discard_progress = 0;
    struct stat existing;
    context.persistent_state.fd = -1;

    if (!safe_token(track_name)) {
        snprintf(error, error_size, "download requires a safe tracker filename");
        return -1;
    }
    if (join_path(temp_dir, sizeof(temp_dir), config->shared_dir, ".downloads") != 0 ||
        ensure_directory(temp_dir, error, error_size) != 0 ||
        lstat(temp_dir, &existing) != 0 || !S_ISDIR(existing.st_mode)) {
        snprintf(error, error_size, "download staging path must be a directory");
        return -1;
    }
    md5_bytes((const unsigned char *)track_name, strlen(track_name), key);
    snprintf(name, sizeof(name), "%s.part", key);
    if (join_path(temp_path, sizeof(temp_path), temp_dir, name) != 0) goto path_error;
    snprintf(name, sizeof(name), "%s.state", key);
    if (join_path(state_path, sizeof(state_path), temp_dir, name) != 0) goto path_error;
    snprintf(name, sizeof(name), "%s.lock", key);
    if (join_path(lock_path, sizeof(lock_path), temp_dir, name) != 0 ||
        join_path(track_path, sizeof(track_path), config->cache_dir, track_name) != 0) goto path_error;
    lock_fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (lock_fd < 0 || fstat(lock_fd, &existing) != 0 || !S_ISREG(existing.st_mode)) {
        snprintf(error, error_size, "cannot open download lock: %s", strerror(errno));
        goto done;
    }
    if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        snprintf(error, error_size, "download already active: %s", track_name);
        status = (errno == EWOULDBLOCK || errno == EAGAIN) ? 1 : -1;
        goto done;
    }
    if (atomic_load(&stop_requested)) {
        snprintf(error, error_size, "download interrupted; progress saved");
        goto done;
    }
    if (tracker_get_and_cache(config, track_name, error, error_size) != 0 ||
        read_metadata(track_path, &metadata, error, error_size) != 0) goto done;
    if (join_path(final_path, sizeof(final_path), config->shared_dir, metadata.filename) != 0)
        goto path_error;
    if (migrate_legacy_progress(temp_dir, &metadata, temp_path, state_path, error, error_size) != 0) goto done;
    if (lstat(final_path, &existing) == 0) {
        /* Recognize verified existing files, including the publish/cleanup crash window. */
        if (S_ISREG(existing.st_mode) &&
            md5_file(final_path, actual_md5, &actual_size, error, error_size) == 0 &&
            actual_size == metadata.size && strcmp(actual_md5, metadata.md5) == 0) {
            status = 0;
            goto completed;
        }
        snprintf(error, error_size, "destination already exists: %s", metadata.filename);
        goto done;
    }
    if (errno != ENOENT) {
        snprintf(error, error_size, "cannot inspect destination: %s", strerror(errno));
        goto done;
    }
    fd = open(temp_path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0 || fstat(fd, &existing) != 0 || !S_ISREG(existing.st_mode)) {
        snprintf(error, error_size, "cannot open durable download file: %s", strerror(errno));
        goto done;
    }
    context.metadata = &metadata;
    context.max_age = config->update_interval * 2U;
    context.delay_ms = config->download_delay_ms;
    context.file_fd = fd;
    context.segment_complete = segment_complete;
    context.callback_context = callback_context;
    if (pthread_mutex_init(&context.mutex, NULL) != 0) {
        snprintf(error, error_size, "cannot initialize download lock");
        goto done;
    }
    mutex_ready = 1;
    if (monotonic_condition_init(&context.changed) != 0) {
        snprintf(error, error_size, "cannot initialize download condition");
        goto done;
    }
    condition_ready = 1;
    if (load_progress(&context, state_path, error, error_size) != 0) goto done;
    printf("download started: %s (%" PRIu64 " bytes)\n",
           metadata.filename, metadata.size);
    fflush(stdout);
    while (context.completed_bytes < metadata.size) {
        uint64_t before = context.completed_bytes;
        download_metadata_t refreshed = {0};
        char refresh_error[512];
        size_t i, worker_count = 0;
        int timed_refresh = 0, refresh_status = -1;
        struct timespec deadline;
        context.next_offset = 0;
        context.failure = DOWNLOAD_OK;
        for (i = 0; i < DOWNLOAD_WORKERS; i++) {
            pthread_mutex_lock(&context.mutex);
            context.active_workers++;
            pthread_mutex_unlock(&context.mutex);
            if (pthread_create(&workers[i], NULL, download_worker, &context) != 0) {
                pthread_mutex_lock(&context.mutex);
                context.active_workers--;
                pthread_mutex_unlock(&context.mutex);
                fail_download(&context, DOWNLOAD_FATAL, "cannot start download worker");
                break;
            }
            worker_count++;
        }
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        deadline.tv_sec += config->update_interval;
        pthread_mutex_lock(&context.mutex);
        while (context.active_workers != 0 && context.failure == DOWNLOAD_OK) {
            int waited = monotonic_condition_wait(&context.changed, &context.mutex, &deadline);
            if (waited == ETIMEDOUT && context.completed_bytes < metadata.size) {
                context.failure = DOWNLOAD_RETRYABLE;
                snprintf(context.error, sizeof(context.error), "periodic tracker refresh");
                timed_refresh = 1;
                break;
            }
            if (waited != 0 && waited != ETIMEDOUT) {
                context.failure = DOWNLOAD_FATAL;
                snprintf(context.error, sizeof(context.error), "download timer failed");
            }
        }
        if (context.failure == DOWNLOAD_RETRYABLE && context.active_workers != 0)
            timed_refresh = 1;
        pthread_mutex_unlock(&context.mutex);
        /* Refresh while old requests finish, without mutating their peer list. */
        if (timed_refresh && !atomic_load(&stop_requested)) {
            refresh_status = refresh_metadata(config, track_name, track_path, &metadata,
                                                &refreshed, refresh_error, sizeof(refresh_error));
        }
        /* Keep refreshing on later ticks too if a slow request spans several
         * intervals. Only the controller owns these pending snapshots. */
        while (timed_refresh && refresh_status == 0) {
            int refresh_again;
            clock_gettime(CLOCK_MONOTONIC, &deadline);
            deadline.tv_sec += config->update_interval;
            pthread_mutex_lock(&context.mutex);
            while (context.active_workers != 0 && context.failure != DOWNLOAD_FATAL &&
                   !atomic_load(&stop_requested)) {
                int waited = monotonic_condition_wait(&context.changed, &context.mutex, &deadline);
                if (waited == ETIMEDOUT) break;
                if (waited != 0) {
                    context.failure = DOWNLOAD_FATAL;
                    snprintf(context.error, sizeof(context.error), "download timer failed");
                }
            }
            refresh_again = context.active_workers != 0 && context.failure != DOWNLOAD_FATAL &&
                            !atomic_load(&stop_requested);
            pthread_mutex_unlock(&context.mutex);
            if (!refresh_again) break;
            {
                download_metadata_t next = {0};
                refresh_status = refresh_metadata(config, track_name, track_path, &metadata,
                                                   &next, refresh_error, sizeof(refresh_error));
                free(refreshed.peers);
                refreshed = next;
            }
        }
        for (i = 0; i < worker_count; i++) pthread_join(workers[i], NULL);
        if (context.failure == DOWNLOAD_FATAL || atomic_load(&stop_requested)) {
            free(refreshed.peers);
            snprintf(error, error_size, "%s", atomic_load(&stop_requested) ?
                     "download interrupted; progress saved" : context.error);
            goto done;
        }
        if (timed_refresh && refresh_status != 0) {
            snprintf(error, error_size, "cannot refresh tracker metadata: %.450s", refresh_error);
            goto done;
        }
        if (context.completed_bytes == metadata.size) {
            free(refreshed.peers);
            break;
        }
        if (context.failure == DOWNLOAD_OK) {
            snprintf(error, error_size, "download workers did not complete every range");
            goto done;
        }
        if (before == context.completed_bytes &&
            no_progress_refreshes >= DOWNLOAD_NO_PROGRESS_REFRESHES) {
            free(refreshed.peers);
            snprintf(error, error_size, "%s", context.error);
            goto done;
        }
        no_progress_refreshes = before == context.completed_bytes ? no_progress_refreshes + 1U : 0U;
        if (!timed_refresh && refresh_metadata(config, track_name, track_path, &metadata,
                                               &refreshed, error, error_size) != 0) goto done;
        free(metadata.peers);
        metadata = refreshed;
    }
    if (fsync(fd) != 0) {
        snprintf(error, error_size, "cannot sync downloaded file: %s", strerror(errno));
        goto done;
    }
    if (md5_file(temp_path, actual_md5, &actual_size, error, error_size) != 0) goto done;
    if (actual_size != metadata.size || strcmp(actual_md5, metadata.md5) != 0) {
        snprintf(error, error_size, "downloaded file size or MD5 does not match tracker");
        discard_progress = 1;
        goto done;
    }
    if (link(temp_path, final_path) != 0) {
        snprintf(error, error_size, "cannot publish downloaded file: %s", strerror(errno));
        goto done;
    }
    status = 0;
completed:
    if (unlink(track_path) != 0 && errno != ENOENT)
        fprintf(stderr, "download completed but cannot remove cached tracker: %s\n", strerror(errno));
    if (result != NULL) {
        strcpy(result->filename, metadata.filename);
        result->size = metadata.size;
    }
    printf("download complete: %s (%" PRIu64 " bytes, MD5 %s)\n", final_path, metadata.size, actual_md5);
    fflush(stdout);
    goto done;
path_error:
    snprintf(error, error_size, "download path is too long");
done:
    if (condition_ready) pthread_cond_destroy(&context.changed);
    if (mutex_ready) pthread_mutex_destroy(&context.mutex);
    free(context.completed);
    closeDownloadState(&context.persistent_state);
    if (fd >= 0) close(fd);
    if (status == 0 || discard_progress) {
        unlink(temp_path);
        unlink(state_path);
    }
    if (lock_fd >= 0) close(lock_fd);
    free(metadata.peers);
    return status;
}
