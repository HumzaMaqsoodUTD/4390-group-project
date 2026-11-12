#ifndef DOWNLOADER_H
#define DOWNLOADER_H

#include "peer_config.h"

#include <stddef.h>
#include <stdint.h>

typedef int (*download_segment_callback_t)(void *context, int staged_fd,
                                           uint64_t start, uint64_t end);

typedef struct {
    char filename[256];
    uint64_t size;
} download_result_t;

/* Returns 0 on verified completion, 1 if another job owns the same file, and
 * -1 on failure. Usable partial progress is retained for restart/retry. */
int download_file(const peer_config_t *config, const char *track_name,
                  download_segment_callback_t segment_complete, void *context,
                  download_result_t *result, char *error, size_t error_size);

/* Stop in-flight work after bounded socket operations, retaining durable state. */
void download_request_stop(void);

#endif
