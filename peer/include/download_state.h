#ifndef DOWNLOAD_STATE_H
#define DOWNLOAD_STATE_H
#include <stdint.h>
#include <stddef.h>
#include <limits.h>
typedef struct { uint64_t start, end; } download_range_t;
#define DOWNLOAD_STATE_RESTART_REQUIRED 1
typedef struct {
    int fd;
    char path[PATH_MAX];
    uint64_t size;
    char md5[33];
} download_state_t;
/* State is append-only; each record is validated against staged file bytes on restart.
 * load returns 1 for an unusable/different identity header, -1 for an I/O error.
 * On nonzero return the state is closed and output ranges are empty.
 * The caller serializes access; the downloader uses its context mutex. */
int loadDownloadState(download_state_t *state, const char *path, int data_fd,
                      uint64_t size, const char *md5, download_range_t **ranges,
                      size_t *count, char *error, size_t error_size);
int markSegmentComplete(download_state_t *state, int data_fd,
                        uint64_t start, uint64_t end);
int saveDownloadState(download_state_t *state);
void removeDownloadState(download_state_t *state);
void closeDownloadState(download_state_t *state);
size_t getMissingSegments(const download_range_t *ranges, size_t count,
                          uint64_t size, download_range_t *missing, size_t capacity);
/* Read-only check used by the upload server. Returns 1 only when the journal
 * contains verified durable bytes covering the complete requested range. */
int downloadRangeAvailable(int state_fd, int data_fd, uint64_t start, uint64_t end);
#endif
