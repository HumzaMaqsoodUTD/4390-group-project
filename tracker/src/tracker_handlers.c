#include "tracker_handlers.h"
#include "peer_utils.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NAME_LIMIT 249U /* Leave six bytes for .track within NAME_MAX == 255. */
#define DESCRIPTION_LIMIT 1023U

struct tracker_store {
    int directory_fd;
    unsigned expiry_seconds;
    unsigned long temporary_id;
    pthread_mutex_t mutex;
};

typedef struct {
    char ip[INET_ADDRSTRLEN];
    unsigned port;
    uint64_t start, end, timestamp;
} peer_range_t;

typedef struct {
    char filename[NAME_LIMIT + 1U];
    uint64_t filesize;
    char description[DESCRIPTION_LIMIT + 1U];
    char md5[33];
    peer_range_t *peers;
    size_t peer_count;
} metadata_t;

typedef struct {
    char *data;
    size_t length;
} buffer_t;

/* Bounded response construction also prevents accidentally serving metadata
 * larger than the existing peer client's one-MiB response limit. */
static int appendf(buffer_t *buffer, const char *format, ...) {
    va_list args, copy;
    int count;
    char *larger;
    va_start(args, format);
    va_copy(copy, args);
    count = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (count < 0 || (size_t)count > TRACKER_REPLY_LIMIT - buffer->length) {
        va_end(args);
        return -1;
    }
    larger = realloc(buffer->data, buffer->length + (size_t)count + 1U);
    if (larger == NULL) {
        va_end(args);
        return -1;
    }
    buffer->data = larger;
    (void)vsnprintf(buffer->data + buffer->length, (size_t)count + 1U, format, args);
    va_end(args);
    buffer->length += (size_t)count;
    return 0;
}

static int number(const char *text, uint64_t *value) {
    char *end;
    unsigned long long parsed;
    const unsigned char *p = (const unsigned char *)text;
    if (*p == '\0') return -1;
    for (; *p; p++) if (!isdigit(*p)) return -1;
    errno = 0;
    parsed = strtoull(text, &end, 10);
    if (errno == ERANGE || *end || parsed > UINT64_MAX) return -1;
    *value = (uint64_t)parsed;
    return 0;
}

static int safe_name(const char *name) {
    size_t length = strlen(name);
    const unsigned char *p = (const unsigned char *)name;
    if (length == 0 || length > NAME_LIMIT || !is_safe_basename(name)) return 0;
    for (; *p; p++) if (isspace(*p) || *p == '<' || *p == '>') return 0;
    return 1;
}

static int valid_md5(const char *text) {
    size_t i;
    if (strlen(text) != 32) return 0;
    for (i = 0; i < 32; i++) if (!isxdigit((unsigned char)text[i])) return 0;
    return 1;
}

static int endpoint(peer_range_t *peer, const char *ip, const char *port) {
    struct in_addr address;
    uint64_t value;
    if (inet_pton(AF_INET, ip, &address) != 1 || number(port, &value) != 0 ||
        value == 0 || value > 65535) return -1;
    if (inet_ntop(AF_INET, &address, peer->ip, sizeof(peer->ip)) == NULL) return -1;
    peer->port = (unsigned)value;
    return 0;
}

static int valid_range(const peer_range_t *peer, uint64_t filesize) {
    return peer->start <= peer->end && peer->end <= filesize &&
           (peer->start < peer->end || filesize == 0);
}

static int add_peer(metadata_t *metadata, const peer_range_t *peer) {
    peer_range_t *larger;
    if (metadata->peer_count >= TRACKER_METADATA_LIMIT / sizeof(*peer)) return -1;
    larger = realloc(metadata->peers, (metadata->peer_count + 1U) * sizeof(*peer));
    if (larger == NULL) return -1;
    metadata->peers = larger;
    metadata->peers[metadata->peer_count++] = *peer;
    return 0;
}

/* Return 1 only for a missing file, -1 for all other errors. Never follow
 * symlinks or block on special files placed in the tracker directory. */
static int read_blob(tracker_store_t *store, const char *track_name, buffer_t *body) {
    struct stat status;
    int fd = openat(store->directory_fd, track_name,
                    O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    size_t used = 0;
    char extra;
    ssize_t count;
    if (fd < 0) return errno == ENOENT ? 1 : -1;
    if (fstat(fd, &status) != 0 || !S_ISREG(status.st_mode) || status.st_size <= 0 ||
        (uint64_t)status.st_size > TRACKER_METADATA_LIMIT) {
        close(fd);
        return -1;
    }
    body->data = malloc((size_t)status.st_size + 1U);
    if (body->data == NULL) { close(fd); return -1; }
    while (used < (size_t)status.st_size) {
        count = read(fd, body->data + used, (size_t)status.st_size - used);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { close(fd); free(body->data); body->data = NULL; return -1; }
        used += (size_t)count;
    }
    do { count = read(fd, &extra, 1); } while (count < 0 && errno == EINTR);
    close(fd);
    if (count != 0 || memchr(body->data, '\0', used) != NULL ||
        body->data[used - 1U] != '\n') {
        free(body->data); body->data = NULL; return -1;
    }
    body->data[used] = '\0';
    body->length = used;
    return 0;
}

static int parse_peer(char *line, peer_range_t *peer) {
    char *fields[5], *cursor = line;
    size_t i;
    for (i = 0; i < 5; i++) {
        char *separator;
        fields[i] = cursor;
        separator = strchr(cursor, ':');
        if (i == 4) { if (separator != NULL) return -1; }
        else {
            if (separator == NULL) return -1;
            *separator = '\0';
            cursor = separator + 1;
        }
    }
    return endpoint(peer, fields[0], fields[1]) != 0 ||
           number(fields[2], &peer->start) != 0 ||
           number(fields[3], &peer->end) != 0 ||
           number(fields[4], &peer->timestamp) != 0 ? -1 : 0;
}

/* Comments and blank lines are ignored, including between metadata headers.
 * An omitted Description header is accepted; the other three are required. */
static int parse_metadata(const buffer_t *body, const char *track_name, metadata_t *metadata) {
    char *copy = strdup(body->data), *line, *save = NULL;
    unsigned seen = 0;
    size_t name_length = strlen(track_name);
    int result = -1;
    if (copy == NULL) return -1;
    for (line = strtok_r(copy, "\n", &save); line != NULL;
         line = strtok_r(NULL, "\n", &save)) {
        size_t length;
        while (*line == ' ' || *line == '\t') line++;
        length = strlen(line);
        if (length > 0 && line[length - 1U] == '\r') line[--length] = '\0';
        if (*line == '\0' || *line == '#') continue;
        if (strncmp(line, "Filename: ", 10) == 0) {
            if ((seen & 1U) || !safe_name(line + 10)) goto done;
            strcpy(metadata->filename, line + 10); seen |= 1U;
        } else if (strncmp(line, "Filesize: ", 10) == 0) {
            if ((seen & 2U) || number(line + 10, &metadata->filesize) != 0) goto done;
            seen |= 2U;
        } else if (strncmp(line, "Description:", 12) == 0) {
            char *description = line + 12;
            if (*description == ' ') description++;
            if ((seen & 4U) || strlen(description) > DESCRIPTION_LIMIT ||
                strchr(description, '\r') != NULL) goto done;
            strcpy(metadata->description, description); seen |= 4U;
        } else if (strncmp(line, "MD5: ", 5) == 0) {
            if ((seen & 8U) || !valid_md5(line + 5)) goto done;
            strcpy(metadata->md5, line + 5); seen |= 8U;
        } else {
            peer_range_t peer = {0};
            if ((seen & 11U) != 11U || parse_peer(line, &peer) != 0 ||
                !valid_range(&peer, metadata->filesize) || add_peer(metadata, &peer) != 0)
                goto done;
        }
    }
    if ((seen & 11U) != 11U || name_length != strlen(metadata->filename) + 6U ||
        strncmp(track_name, metadata->filename, name_length - 6U) != 0 ||
        strcmp(track_name + name_length - 6U, ".track") != 0) goto done;
    result = 0;
done:
    free(copy);
    return result;
}

static int readTrackerFile(tracker_store_t *store, const char *name,
                            metadata_t *metadata, buffer_t *body) {
    int result = read_blob(store, name, body);
    return result != 0 ? result : parse_metadata(body, name, metadata);
}

static int serialize(const metadata_t *metadata, buffer_t *body) {
    size_t i;
    if (appendf(body, "Filename: %s\nFilesize: %" PRIu64 "\nDescription: %s\n"
                 "MD5: %s\n#list of peers follows next\n",
                 metadata->filename, metadata->filesize,
                 metadata->description, metadata->md5) != 0) return -1;
    for (i = 0; i < metadata->peer_count; i++) {
        const peer_range_t *peer = &metadata->peers[i];
        if (appendf(body, "%s:%u:%" PRIu64 ":%" PRIu64 ":%" PRIu64 "\n",
                     peer->ip, peer->port, peer->start, peer->end, peer->timestamp) != 0)
            return -1;
    }
    return body->length <= TRACKER_METADATA_LIMIT ? 0 : -1;
}

/* Publish only complete, fsynced files. linkat makes CREATE no-clobber;
 * renameat replaces UPDATE atomically. Both run under the store mutex. */
static int writeTrackerFile(tracker_store_t *store, const char *name,
                             const metadata_t *metadata, int create) {
    buffer_t body = {0};
    char temporary[96];
    int fd = -1, result = -1;
    size_t written = 0;
    if (serialize(metadata, &body) != 0) goto done;
    (void)snprintf(temporary, sizeof(temporary), ".tracker-%ld-%lu.tmp",
                   (long)getpid(), ++store->temporary_id);
    fd = openat(store->directory_fd, temporary,
                 O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) goto done;
    while (written < body.length) {
        ssize_t count = write(fd, body.data + written, body.length - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) goto cleanup;
        written += (size_t)count;
    }
    if (fsync(fd) != 0) goto cleanup;
    if (close(fd) != 0) { fd = -1; goto cleanup; }
    fd = -1;
    if (create) {
        if (linkat(store->directory_fd, temporary, store->directory_fd, name, 0) == 0)
            result = 0;
        else if (errno == EEXIST) result = 1;
    } else if (renameat(store->directory_fd, temporary, store->directory_fd, name) == 0) {
        result = 0;
    }
cleanup:
    if (fd >= 0) close(fd);
    (void)unlinkat(store->directory_fd, temporary, 0);
done:
    free(body.data);
    return result;
}

static int create_tracker(tracker_store_t *store, char **tokens, size_t count,
                           buffer_t *reply) {
    metadata_t metadata = {0};
    peer_range_t seed = {0};
    char name[256];
    size_t md5_index = count == 7 ? 4U : 3U;
    const char *status = "fail";
    time_t now = time(NULL);
    /* Description can be omitted entirely, or supplied as one underscore token. */
    if ((count != 7 && count != 6) || !safe_name(tokens[1]) ||
        number(tokens[2], &metadata.filesize) != 0 ||
        !valid_md5(tokens[md5_index]) || now < 0 ||
        endpoint(&seed, tokens[md5_index + 1U], tokens[md5_index + 2U]) != 0)
        goto done;
    strcpy(metadata.filename, tokens[1]);
    if (count == 7) {
        size_t i;
        if (strlen(tokens[3]) > DESCRIPTION_LIMIT) goto done;
        strcpy(metadata.description, tokens[3]);
        for (i = 0; metadata.description[i]; i++)
            if (metadata.description[i] == '_') metadata.description[i] = ' ';
    }
    strcpy(metadata.md5, tokens[md5_index]);
    seed.end = metadata.filesize;
    seed.timestamp = (uint64_t)now;
    if (add_peer(&metadata, &seed) != 0) goto done;
    (void)snprintf(name, sizeof(name), "%s.track", metadata.filename);
    {
        int result = writeTrackerFile(store, name, &metadata, 1);
        status = result == 0 ? "succ" : result == 1 ? "ferr" : "fail";
    }
done:
    free(metadata.peers);
    return appendf(reply, "<createtracker %s>\n", status);
}

static int update_tracker(tracker_store_t *store, char **tokens, size_t count,
                           buffer_t *reply) {
    metadata_t metadata = {0};
    buffer_t body = {0};
    peer_range_t incoming = {0};
    const char *status = "fail";
    const char *filename = count > 1 && safe_name(tokens[1]) ? tokens[1] : "invalid";
    char name[256];
    time_t now = time(NULL);
    size_t i, kept;
    int result;
    if (count != 6 || !safe_name(tokens[1]) || now < 0 ||
        number(tokens[2], &incoming.start) != 0 || number(tokens[3], &incoming.end) != 0 ||
        endpoint(&incoming, tokens[4], tokens[5]) != 0) goto done;
    (void)snprintf(name, sizeof(name), "%s.track", filename);
    result = readTrackerFile(store, name, &metadata, &body);
    if (result != 0) { if (result == 1) status = "ferr"; goto done; }
    if (!valid_range(&incoming, metadata.filesize)) goto done;
    incoming.timestamp = (uint64_t)now;
    /* Prune expired rows before refreshing. Each endpoint/range is independent:
     * a peer may advertise multiple disjoint completed segments. Exact repeats
     * refresh a row; changed ranges remain separate until their own expiry. */
    for (i = 0, kept = 0; i < metadata.peer_count; i++) {
        peer_range_t peer = metadata.peers[i];
        if (incoming.timestamp >= peer.timestamp &&
            incoming.timestamp - peer.timestamp >= store->expiry_seconds) continue;
        if (strcmp(peer.ip, incoming.ip) == 0 && peer.port == incoming.port &&
            peer.start == incoming.start && peer.end == incoming.end) continue;
        metadata.peers[kept++] = peer;
    }
    metadata.peer_count = kept;
    if (add_peer(&metadata, &incoming) != 0) goto done;
    if (writeTrackerFile(store, name, &metadata, 0) == 0) status = "succ";
done:
    free(body.data);
    free(metadata.peers);
    return appendf(reply, "<updatetracker %s %s>\n", filename, status);
}

static int compare_names(const void *left, const void *right) {
    return strcmp(*(const char *const *)left, *(const char *const *)right);
}

static int list_trackers(tracker_store_t *store, buffer_t *reply) {
    DIR *directory;
    struct dirent *entry;
    char **names = NULL;
    size_t count = 0, i;
    buffer_t rows = {0};
    int fd = openat(store->directory_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int result = -1;
    if (fd < 0) goto done;
    directory = fdopendir(fd);
    if (directory == NULL) { close(fd); goto done; }
    for (;;) {
        size_t length;
        char **larger;
        errno = 0;
        entry = readdir(directory);
        if (entry == NULL) { if (errno != 0) goto scan_error; break; }
        length = strlen(entry->d_name);
        if (length <= 6 || length > 255 || strcmp(entry->d_name + length - 6, ".track") != 0)
            continue;
        if (count >= TRACKER_REPLY_LIMIT / 64U) goto scan_error;
        larger = realloc(names, (count + 1U) * sizeof(*names));
        if (larger == NULL) goto scan_error;
        names = larger;
        names[count] = strdup(entry->d_name);
        if (names[count] == NULL) goto scan_error;
        count++;
    }
    closedir(directory);
    if (count > 1) qsort(names, count, sizeof(*names), compare_names);
    for (i = 0; i < count; i++) {
        metadata_t metadata = {0};
        buffer_t body = {0};
        int read_result = readTrackerFile(store, names[i], &metadata, &body);
        int appended = read_result == 0 ? appendf(&rows, "<%zu %s %" PRIu64 " %s>\n",
                             i + 1U, metadata.filename, metadata.filesize, metadata.md5) : -1;
        free(body.data); free(metadata.peers);
        if (appended != 0) goto done;
    }
    result = appendf(reply, "<REP LIST %zu>\n%s<REP LIST END>\n", count,
                       rows.data != NULL ? rows.data : "");
    goto done;
scan_error:
    closedir(directory);
done:
    for (i = 0; i < count; i++) free(names[i]);
    free(names); free(rows.data);
    if (result != 0) {
        free(reply->data); reply->data = NULL; reply->length = 0;
        return appendf(reply, "<REP LIST fail>\n");
    }
    return 0;
}

static int get_tracker(tracker_store_t *store, char **tokens, size_t count,
                        buffer_t *reply) {
    buffer_t body = {0};
    metadata_t metadata = {0};
    char digest[33], filename[NAME_LIMIT + 1U];
    size_t length;
    int result = -1;
    if (count != 2) goto done;
    length = strlen(tokens[1]);
    if (length <= 6 || length > 255 || strcmp(tokens[1] + length - 6, ".track") != 0)
        goto done;
    memcpy(filename, tokens[1], length - 6U); filename[length - 6U] = '\0';
    if (!safe_name(filename) || readTrackerFile(store, tokens[1], &metadata, &body) != 0)
        goto done;
    /* Hash EXACTLY the raw bytes between the framing lines, including the
     * trailing newline. This is distinct from the shared-file MD5 header. */
    if (md5_bytes((const unsigned char *)body.data, body.length, digest) != 0) goto done;
    result = appendf(reply, "<REP GET BEGIN>\n%s<REP GET END %s>\n", body.data, digest);
done:
    free(body.data); free(metadata.peers);
    if (result != 0) {
        free(reply->data); reply->data = NULL; reply->length = 0;
        return appendf(reply, "<REP GET fail>\n");
    }
    return 0;
}

tracker_store_t *tracker_store_open(const char *directory, unsigned expiry_seconds) {
    tracker_store_t *store;
    if (directory == NULL || *directory == '\0') { errno = EINVAL; return NULL; }
    if (mkdir(directory, 0755) != 0 && errno != EEXIST) return NULL;
    store = calloc(1, sizeof(*store));
    if (store == NULL) return NULL;
    store->directory_fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (store->directory_fd < 0) { free(store); return NULL; }
    store->expiry_seconds = expiry_seconds == 0 ? TRACKER_DEFAULT_EXPIRY : expiry_seconds;
    {
        int result = pthread_mutex_init(&store->mutex, NULL);
        if (result != 0) {
            close(store->directory_fd); free(store); errno = result; return NULL;
        }
    }
    return store;
}

void tracker_store_close(tracker_store_t *store) {
    if (store == NULL) return;
    (void)pthread_mutex_destroy(&store->mutex);
    close(store->directory_fd);
    free(store);
}

void tracker_reply_free(char *reply) { free(reply); }

static int execute(tracker_store_t *store, const char *request, size_t length,
                     const char *expected, char **reply, size_t *reply_length) {
    char frame[TRACKER_REQUEST_LIMIT + 1U];
    char *tokens[9] = {0}, *token, *save = NULL;
    size_t count = 0, i;
    int valid = 1, result;
    buffer_t output = {0};
    if (reply != NULL) *reply = NULL;
    if (reply_length != NULL) *reply_length = 0;
    if (store == NULL || request == NULL || reply == NULL || reply_length == NULL)
        return -1;
    if (length < 3 || length > TRACKER_REQUEST_LIMIT || request[0] != '<' ||
        request[length - 1U] != '\n' || request[length - 2U] != '>' ||
        memchr(request, '\0', length) != NULL) {
        if (appendf(&output, "<unknown fail>\n") != 0) return -1;
        *reply = output.data;
        *reply_length = output.length;
        return 0;
    }
    memcpy(frame, request + 1, length - 3U); frame[length - 3U] = '\0';
    for (i = 0; i < length - 3U; i++) {
        unsigned char ch = (unsigned char)frame[i];
        if ((ch < 32 && ch != '\t') || ch == 127 || ch == '<' || ch == '>') valid = 0;
    }
    for (token = strtok_r(frame, " \t", &save); token != NULL;
         token = strtok_r(NULL, " \t", &save)) {
        if (count == 9) { valid = 0; break; }
        tokens[count++] = token;
    }
    if (count == 0 || (expected != NULL && strcmp(tokens[0], expected) != 0)) valid = 0;
    result = pthread_mutex_lock(&store->mutex);
    if (result != 0) return -1;
    if (count > 0 && strcmp(tokens[0], "createtracker") == 0) {
        result = valid ? create_tracker(store, tokens, count, &output) :
                         appendf(&output, "<createtracker fail>\n");
    } else if (count > 0 && strcmp(tokens[0], "updatetracker") == 0) {
        result = update_tracker(store, tokens, valid ? count : 0, &output);
    } else if (count > 0 && strcmp(tokens[0], "REQ") == 0) {
        result = valid && count == 2 && strcmp(tokens[1], "LIST") == 0 ?
                 list_trackers(store, &output) : appendf(&output, "<REP LIST fail>\n");
    } else if (count > 0 && strcmp(tokens[0], "GET") == 0) {
        result = get_tracker(store, tokens, valid ? count : 0, &output);
    } else result = appendf(&output, "<unknown fail>\n");
    (void)pthread_mutex_unlock(&store->mutex);
    if (result != 0) { free(output.data); return -1; }
    *reply = output.data; *reply_length = output.length;
    return 0;
}

int tracker_dispatch(tracker_store_t *store, const char *request, size_t length,
                     char **reply, size_t *reply_length) {
    return execute(store, request, length, NULL, reply, reply_length);
}

int handleCreateTracker(tracker_store_t *store, const char *request, size_t length,
                        char **reply, size_t *reply_length) {
    return execute(store, request, length, "createtracker", reply, reply_length);
}

int handleUpdateTracker(tracker_store_t *store, const char *request, size_t length,
                        char **reply, size_t *reply_length) {
    return execute(store, request, length, "updatetracker", reply, reply_length);
}

int handleList(tracker_store_t *store, const char *request, size_t length,
               char **reply, size_t *reply_length) {
    return execute(store, request, length, "REQ", reply, reply_length);
}

int handleGetTracker(tracker_store_t *store, const char *request, size_t length,
                     char **reply, size_t *reply_length) {
    return execute(store, request, length, "GET", reply, reply_length);
}
