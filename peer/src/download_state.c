#include "download_state.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

static int compare_ranges(const void *left, const void *right) {
    const download_range_t *a = left;
    const download_range_t *b = right;
    if (a->start < b->start) return -1;
    if (a->start > b->start) return 1;
    if (a->end < b->end) return -1;
    if (a->end > b->end) return 1;
    return 0;
}

/* Preserve Person 5's P2PSTATE1/FNV-1a journal format. These hashes detect
 * accidental checkpoint changes; final whole-file MD5 remains authoritative. */
static int chunk_hash(int fd, uint64_t start, uint64_t end, uint64_t *hash) {
    unsigned char buffer[4096];
    uint64_t value = UINT64_C(14695981039346656037);
    while (start < end) {
        size_t wanted = end - start < sizeof(buffer) ? (size_t)(end - start) : sizeof(buffer);
        ssize_t count = pread(fd, buffer, wanted, (off_t)start);
        size_t i;
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return -1;
        for (i = 0; i < (size_t)count; i++) {
            value ^= buffer[i]; value *= UINT64_C(1099511628211);
        }
        start += (uint64_t)count;
    }
    *hash = value;
    return 0;
}

static int write_all(int fd, const char *data, size_t length) {
    while (length) {
        ssize_t count = write(fd, data, length);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { if (count == 0) errno = EIO; return -1; }
        data += count; length -= (size_t)count;
    }
    return 0;
}

static int number(const char *text, int base, uint64_t *value) {
    const unsigned char *p = (const unsigned char *)text;
    char *end;
    unsigned long long parsed;
    if (!p || !*p) return -1;
    for (; *p; p++) if (base == 16 ? !isxdigit(*p) : !isdigit(*p)) return -1;
    errno = 0;
    parsed = strtoull(text, &end, base);
    if (errno == ERANGE || *end) return -1;
    *value = (uint64_t)parsed;
    return 0;
}

int loadDownloadState(download_state_t *state, const char *path, int data_fd,
                      uint64_t size, const char *md5, download_range_t **ranges,
                      size_t *count, char *error, size_t error_size) {
    FILE *stream = NULL;
    struct stat status;
    char header[128], line[256];
    size_t capacity = 0, i;
    off_t good_offset;
    int length, saved_errno;
    if (ranges) *ranges = NULL;
    if (count) *count = 0;
    if (!state) return -1;
    memset(state, 0, sizeof(*state)); state->fd = -1;
    if (!path || !md5 || !ranges || !count || data_fd < 0 ||
        strlen(path) >= sizeof(state->path) || strlen(md5) != 32 || size > INT64_MAX) {
        errno = EINVAL; goto io_error;
    }
    for (i = 0; i < 32; i++) if (!isxdigit((unsigned char)md5[i])) { errno = EINVAL; goto io_error; }
    strcpy(state->path, path); strcpy(state->md5, md5); state->size = size;
    length = snprintf(header, sizeof(header), "P2PSTATE1 %" PRIu64 " %s\n", size, md5);
    if (length < 0 || (size_t)length >= sizeof(header)) { errno = EINVAL; goto io_error; }
    state->fd = open(path, O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (state->fd < 0 || fstat(state->fd, &status) != 0) goto io_error;
    if (!S_ISREG(status.st_mode)) { errno = EINVAL; goto io_error; }
    if (status.st_size == 0) {
        if (write_all(state->fd, header, (size_t)length) != 0 || fsync(state->fd) != 0) goto io_error;
        return 0;
    }
    {
        int copy = dup(state->fd);
        if (copy < 0) goto io_error;
        stream = fdopen(copy, "r");
        if (!stream) { close(copy); goto io_error; }
    }
    if (!fgets(line, sizeof(line), stream) || strcmp(line, header) != 0) {
        fclose(stream);
        closeDownloadState(state);
        if (error && error_size) snprintf(error, error_size, "download state does not match tracker identity");
        return DOWNLOAD_STATE_RESTART_REQUIRED;
    }
    good_offset = ftello(stream);
    while (fgets(line, sizeof(line), stream)) {
        char *save = NULL, *start_text, *end_text, *hash_text;
        uint64_t start, end, expected, actual;
        if (!strchr(line, '\n')) break;
        good_offset = ftello(stream);
        start_text = strtok_r(line, " \t\r\n", &save);
        end_text = strtok_r(NULL, " \t\r\n", &save);
        hash_text = strtok_r(NULL, " \t\r\n", &save);
        if (!start_text || !end_text || !hash_text || strtok_r(NULL, " \t\r\n", &save) ||
            number(start_text, 10, &start) != 0 || number(end_text, 10, &end) != 0 ||
            number(hash_text, 16, &expected) != 0 || start >= end || end > size ||
            chunk_hash(data_fd, start, end, &actual) != 0 || actual != expected) continue;
        if (*count == capacity) {
            download_range_t *grown;
            size_t next;
            if (capacity > SIZE_MAX / 2) { errno = ENOMEM; goto io_error; }
            next = capacity ? capacity * 2 : 16;
            if (next > SIZE_MAX / sizeof(**ranges)) { errno = ENOMEM; goto io_error; }
            grown = realloc(*ranges, next * sizeof(**ranges));
            if (!grown) goto io_error;
            *ranges = grown; capacity = next;
        }
        (*ranges)[*count].start = start; (*ranges)[*count].end = end; ++*count;
    }
    if (ferror(stream)) goto io_error;
    fclose(stream); stream = NULL;
    if (good_offset < 0 || ftruncate(state->fd, good_offset) != 0 || fsync(state->fd) != 0) goto io_error;
    return 0;
io_error:
    saved_errno = errno;
    if (stream) fclose(stream);
    closeDownloadState(state);
    if (ranges) { free(*ranges); *ranges = NULL; }
    if (count) *count = 0;
    if (error && error_size) snprintf(error, error_size, "cannot load download state: %s", strerror(saved_errno));
    return -1;
}

int markSegmentComplete(download_state_t *state, int data_fd, uint64_t start, uint64_t end) {
    uint64_t hash;
    char line[128];
    int length;
    if (!state || state->fd < 0 || start >= end || end > state->size ||
        chunk_hash(data_fd, start, end, &hash) != 0 || fsync(data_fd) != 0) return -1;
    length = snprintf(line, sizeof(line), "%" PRIu64 " %" PRIu64 " %016" PRIx64 "\n", start, end, hash);
    if (length < 0 || (size_t)length >= sizeof(line)) return -1;
    return write_all(state->fd, line, (size_t)length) == 0 && fsync(state->fd) == 0 ? 0 : -1;
}
int saveDownloadState(download_state_t *state) { return state->fd >= 0 ? fsync(state->fd) : -1; }
void closeDownloadState(download_state_t *state) { if (state->fd >= 0) close(state->fd); state->fd = -1; }
void removeDownloadState(download_state_t *state) { closeDownloadState(state); unlink(state->path); }
size_t getMissingSegments(const download_range_t *ranges, size_t count,
                          uint64_t size, download_range_t *missing, size_t capacity) {
    uint64_t pos = 0;
    size_t found = 0, i;
    /* Input ranges may overlap or be unordered; scan to find the furthest covering end. */
    while (pos < size) {
        uint64_t covered = pos, next = size;
        for (i = 0; i < count; ++i) {
            if (ranges[i].start <= pos && ranges[i].end > covered) covered = ranges[i].end;
            else if (ranges[i].start > pos && ranges[i].start < next) next = ranges[i].start;
        }
        if (covered > pos) { pos = covered; continue; }
        if (found < capacity && missing) { missing[found].start = pos; missing[found].end = next; }
        ++found; pos = next;
    }
    return found;
}

int downloadRangeAvailable(int state_fd, int data_fd, uint64_t start, uint64_t end) {
    struct stat state_status, data_status;
    FILE *stream = NULL;
    download_range_t *ranges = NULL;
    size_t count = 0, capacity = 0, i;
    uint64_t size, cursor;
    char md5[64], line[256], extra;
    int copy = -1, available = 0;
    if (state_fd < 0 || data_fd < 0 || start >= end ||
        fstat(state_fd, &state_status) != 0 || !S_ISREG(state_status.st_mode) ||
        fstat(data_fd, &data_status) != 0 || !S_ISREG(data_status.st_mode)) return 0;
    copy = dup(state_fd);
    if (copy < 0 || lseek(copy, 0, SEEK_SET) < 0 || (stream = fdopen(copy, "r")) == NULL) {
        if (copy >= 0) close(copy);
        return 0;
    }
    copy = -1;
    if (!fgets(line, sizeof(line), stream) ||
        sscanf(line, "P2PSTATE1 %" SCNu64 " %63s %c", &size, md5, &extra) != 2 ||
        strlen(md5) != 32 || end > size || end > (uint64_t)data_status.st_size) goto done;
    for (i = 0; i < 32; i++) if (!isxdigit((unsigned char)md5[i])) goto done;
    while (fgets(line, sizeof(line), stream)) {
        uint64_t range_start, range_end, expected, actual;
        char *save = NULL, *start_text, *end_text, *hash_text;
        download_range_t *grown;
        if (!strchr(line, '\n')) continue;
        start_text = strtok_r(line, " \t\r\n", &save);
        end_text = strtok_r(NULL, " \t\r\n", &save);
        hash_text = strtok_r(NULL, " \t\r\n", &save);
        if (!start_text || !end_text || !hash_text || strtok_r(NULL, " \t\r\n", &save) ||
            number(start_text, 10, &range_start) != 0 ||
            number(end_text, 10, &range_end) != 0 ||
            number(hash_text, 16, &expected) != 0 || range_start >= range_end ||
            range_end > size || range_end <= start || range_start >= end) continue;
        if (chunk_hash(data_fd, range_start, range_end, &actual) != 0 || actual != expected)
            continue;
        if (count == capacity) {
            size_t next = capacity ? capacity * 2U : 8U;
            if (next < capacity || next > SIZE_MAX / sizeof(*ranges)) goto done;
            grown = realloc(ranges, next * sizeof(*ranges));
            if (!grown) goto done;
            ranges = grown;
            capacity = next;
        }
        ranges[count++] = (download_range_t){range_start, range_end};
    }
    if (ferror(stream) || count == 0) goto done;
    qsort(ranges, count, sizeof(*ranges), compare_ranges);
    cursor = start;
    for (i = 0; i < count && cursor < end; i++) {
        if (ranges[i].start > cursor) break;
        if (ranges[i].end > cursor) cursor = ranges[i].end;
    }
    available = cursor >= end;
done:
    if (stream) fclose(stream);
    free(ranges);
    return available;
}
