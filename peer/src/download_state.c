#include "download_state.h"
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

/* FNV-1a detects accidental changes to persisted chunks; final MD5 remains authoritative. */
static int chunk_hash(int fd, uint64_t start, uint64_t end, uint64_t *hash) {
    unsigned char buf[4096];
    uint64_t h = UINT64_C(14695981039346656037);
    while (start < end) {
        size_t n = (end - start) < sizeof(buf) ? (size_t)(end - start) : sizeof(buf);
        ssize_t got = pread(fd, buf, n, (off_t)start);
        size_t i;
        if (got != (ssize_t)n) return -1;
        for (i = 0; i < n; ++i) { h ^= buf[i]; h *= UINT64_C(1099511628211); }
        start += n;
    }
    *hash = h;
    return 0;
}

int loadDownloadState(download_state_t *state, const char *path, int data_fd,
                      uint64_t size, const char *md5, download_range_t **ranges,
                      size_t *count, char *error, size_t error_size) {
    FILE *stream;
    char line[256], saved_md5[64];
    uint64_t saved_size;
    size_t capacity = 0;
    memset(state, 0, sizeof(*state));
    state->fd = -1;
    *ranges = NULL; *count = 0;
    if (strlen(path) >= sizeof(state->path) || strlen(md5) != 32) return -1;
    strcpy(state->path, path); strcpy(state->md5, md5); state->size = size;
    stream = fopen(path, "r");
    if (stream != NULL) {
        if (fgets(line, sizeof(line), stream) == NULL ||
            sscanf(line, "P2PSTATE1 %" SCNu64 " %63s", &saved_size, saved_md5) != 2 ||
            saved_size != size || strcmp(saved_md5, md5) != 0) {
            fclose(stream);
            snprintf(error, error_size, "download state does not match tracker identity");
            return -1;
        }
        while (fgets(line, sizeof(line), stream)) {
            uint64_t start, end, expected, actual;
            char extra;
            download_range_t *grown;
            if (sscanf(line, " %" SCNu64 " %" SCNu64 " %" SCNx64 " %c",
                       &start, &end, &expected, &extra) != 3 ||
                start >= end || end > size ||
                chunk_hash(data_fd, start, end, &actual) != 0 || actual != expected) {
                /* A torn or corrupt record is not trusted. */
                continue;
            }
            if (*count == capacity) {
                capacity = capacity ? capacity * 2 : 16;
                grown = realloc(*ranges, capacity * sizeof(**ranges));
                if (grown == NULL) { fclose(stream); free(*ranges); *ranges = NULL; return -1; }
                *ranges = grown;
            }
            (*ranges)[*count].start = start; (*ranges)[*count].end = end;
            ++*count;
        }
        fclose(stream);
    } else if (errno != ENOENT) {
        snprintf(error, error_size, "cannot read download state: %s", strerror(errno));
        return -1;
    }
    state->fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (state->fd < 0) return -1;
    if (lseek(state->fd, 0, SEEK_END) == 0) {
        char header[128];
        int n = snprintf(header, sizeof(header), "P2PSTATE1 %" PRIu64 " %s\n", size, md5);
        if (write(state->fd, header, (size_t)n) != n || fsync(state->fd) != 0) {
            closeDownloadState(state); return -1;
        }
    }
    return 0;
}

int markSegmentComplete(download_state_t *state, int data_fd,
                        uint64_t start, uint64_t end) {
    uint64_t hash;
    char line[128];
    int n;
    if (state->fd < 0 || start >= end || end > state->size ||
        chunk_hash(data_fd, start, end, &hash) != 0 || fsync(data_fd) != 0) return -1;
    n = snprintf(line, sizeof(line), "%" PRIu64 " %" PRIu64 " %016" PRIx64 "\n", start, end, hash);
    return write(state->fd, line, (size_t)n) == n && fsync(state->fd) == 0 ? 0 : -1;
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
