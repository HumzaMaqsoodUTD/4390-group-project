#include "download_state.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int main(void) {
    char dir[] = "/tmp/p2p-recovery-XXXXXX", path[512], data[512], err[256] = {0};
    char md5[] = "0123456789abcdef0123456789abcdef";
    download_state_t state;
    download_range_t *ranges = NULL, missing[4];
    size_t count = 0;
    int fd;
    assert(mkdtemp(dir));
    snprintf(path, sizeof(path), "%s/progress", dir);
    snprintf(data, sizeof(data), "%s/data", dir);
    fd = open(data, O_CREAT | O_RDWR, 0600);
    assert(fd >= 0 && write(fd, "abcdefgh", 8) == 8);
    assert(loadDownloadState(&state, path, fd, 8, md5, &ranges, &count, err, sizeof(err)) == 0);
    assert(count == 0);
    assert(markSegmentComplete(&state, fd, 0, 4) == 0);
    closeDownloadState(&state);
    assert(loadDownloadState(&state, path, fd, 8, md5, &ranges, &count, err, sizeof(err)) == 0);
    assert(count == 1 && ranges[0].start == 0 && ranges[0].end == 4);
    assert(getMissingSegments(ranges, count, 8, missing, 4) == 1);
    assert(missing[0].start == 4 && missing[0].end == 8);
    free(ranges); ranges = NULL;
    /* Corrupted staged bytes must invalidate the saved segment. */
    assert(pwrite(fd, "Z", 1, 0) == 1);
    closeDownloadState(&state);
    assert(loadDownloadState(&state, path, fd, 8, md5, &ranges, &count, err, sizeof(err)) == 0);
    assert(count == 0);
    removeDownloadState(&state);
    free(ranges);
    close(fd); unlink(data); rmdir(dir);
    puts("PASS persistent segment recovery and corruption detection");
    return 0;
}
