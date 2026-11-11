#ifndef TRACKER_HANDLERS_H
#define TRACKER_HANDLERS_H

#include <stddef.h>

#define TRACKER_DEFAULT_EXPIRY 900U
#define TRACKER_REQUEST_LIMIT 2048U
#define TRACKER_METADATA_LIMIT (512U * 1024U)
#define TRACKER_REPLY_LIMIT (1024U * 1024U)

typedef struct tracker_store tracker_store_t;

/* Share ONE store among all pthread workers. Close it after workers have joined.
 * This module synchronizes threads in one process, not independent forked writers.
 * Open creates the directory if absent; expiry_seconds == 0 selects 900 seconds. */
tracker_store_t *tracker_store_open(const char *directory, unsigned expiry_seconds);
void tracker_store_close(tracker_store_t *store);

/* Accept one complete <command>\n frame. Replies are allocated by the module.
 * Protocol failures return 0 with an error reply; -1 means no reply was built.
 * The caller sends all reply_length bytes, frees the reply, and closes its socket.
 * These functions never access a socket. Do not acquire an external store lock.
 * On any return, reply/length are initialized to NULL/0 if provided. */
int tracker_dispatch(tracker_store_t *store, const char *request, size_t length,
                     char **reply, size_t *reply_length);
int handleCreateTracker(tracker_store_t *store, const char *request, size_t length,
                        char **reply, size_t *reply_length);
int handleUpdateTracker(tracker_store_t *store, const char *request, size_t length,
                        char **reply, size_t *reply_length);
int handleList(tracker_store_t *store, const char *request, size_t length,
               char **reply, size_t *reply_length);
int handleGetTracker(tracker_store_t *store, const char *request, size_t length,
                     char **reply, size_t *reply_length);
void tracker_reply_free(char *reply);

#endif
