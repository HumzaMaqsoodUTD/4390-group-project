#include "download_state.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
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
    {
        int state_fd = open(path, O_RDONLY);
        assert(state_fd >= 0);
        assert(downloadRangeAvailable(state_fd, fd, 0, 4) == 1);
        assert(downloadRangeAvailable(state_fd, fd, 0, 8) == 0);
        assert(downloadRangeAvailable(state_fd, fd, 4, 8) == 0);
        close(state_fd);
    }
    {
        int tail = open(path, O_WRONLY | O_APPEND);
        assert(tail >= 0 && write(tail, "torn-tail", 9) == 9);
        close(tail);
    }
    assert(loadDownloadState(&state, path, fd, 8, md5, &ranges, &count, err, sizeof(err)) == 0);
    assert(count == 1 && ranges[0].start == 0 && ranges[0].end == 4);
    assert(getMissingSegments(ranges, count, 8, missing, 4) == 1);
    assert(missing[0].start == 4 && missing[0].end == 8);
    free(ranges); ranges = NULL;
    assert(markSegmentComplete(&state, fd, 4, 8) == 0);
    assert(saveDownloadState(&state) == 0);
    closeDownloadState(&state);
    {
        int state_fd = open(path, O_RDONLY);
        assert(state_fd >= 0);
        assert(downloadRangeAvailable(state_fd, fd, 0, 8) == 1);
        close(state_fd);
    }
    assert(loadDownloadState(&state, path, fd, 8, md5, &ranges, &count, err, sizeof(err)) == 0);
    assert(count == 2 && getMissingSegments(ranges, count, 8, missing, 4) == 0);
    free(ranges); ranges = NULL;
    /* Corrupted staged bytes must invalidate the saved segment. */
    assert(pwrite(fd, "Z", 1, 0) == 1);
    closeDownloadState(&state);
    assert(loadDownloadState(&state, path, fd, 8, md5, &ranges, &count, err, sizeof(err)) == 0);
    assert(count == 1 && ranges[0].start == 4 && ranges[0].end == 8);
    free(ranges); ranges = NULL;
    closeDownloadState(&state);
    assert(loadDownloadState(&state, path, fd, 9, md5, &ranges, &count, err, sizeof(err)) == DOWNLOAD_STATE_RESTART_REQUIRED);
    assert(state.fd == -1 && ranges == NULL && count == 0);
    assert(loadDownloadState(&state, path, fd, 8, md5, &ranges, &count, err, sizeof(err)) == 0);
    removeDownloadState(&state);
    free(ranges);
    ranges = NULL;
    assert(symlink(data, path) == 0);
    assert(loadDownloadState(&state, path, fd, 8, md5, &ranges, &count, err, sizeof(err)) == -1);
    assert(state.fd == -1 && ranges == NULL && count == 0);
    assert(unlink(path) == 0 && mkfifo(path, 0600) == 0);
    assert(loadDownloadState(&state, path, fd, 8, md5, &ranges, &count, err, sizeof(err)) == -1);
    unlink(path);
    close(fd); unlink(data); rmdir(dir);
    puts("PASS persistent segment recovery and corruption detection");
    return 0;
}
