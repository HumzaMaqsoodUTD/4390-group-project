#include "downloader.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    int reject;
    uint64_t total;
} callback_state_t;

static int on_segment(void *opaque, int staged_fd, uint64_t start, uint64_t end) {
    callback_state_t *state = opaque;
    unsigned char first;
    if (pread(staged_fd, &first, 1, (off_t)start) != 1) {
        return -1;
    }
    printf("SEGMENT %" PRIu64 " %" PRIu64 " %u\n", start, end, (unsigned)first);
    state->total += end - start;
    return state->reject ? -1 : 0;
}

int main(int argc, char **argv) {
    peer_config_t config;
    download_result_t result;
    callback_state_t state = {0, 0};
    char error[512];
    int status;
    if (argc != 3) {
        return 2;
    }
    state.reject = strcmp(argv[2], "reject") == 0;
    if (peer_config_load(&config, argv[1], error, sizeof(error)) != 0) {
        fprintf(stderr, "%s\n", error);
        return 2;
    }
    status = download_file(&config, "sample.bin.track", on_segment, &state,
                           &result, error, sizeof(error));
    if (status != 0) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    if (state.total != result.size) {
        fprintf(stderr, "callback ranges do not cover the file\n");
        return 2;
    }
    return 0;
}
