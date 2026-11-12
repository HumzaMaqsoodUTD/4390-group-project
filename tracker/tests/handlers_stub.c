/* Networking-test fixture only. Production links the real store/dispatcher. */
#define _POSIX_C_SOURCE 200809L
#include "tracker_handlers.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct tracker_store { int unused; };

tracker_store_t *tracker_store_open(const char *directory, unsigned expiry) {
    (void)directory;
    (void)expiry;
    return calloc(1, sizeof(tracker_store_t));
}

void tracker_store_close(tracker_store_t *store) { free(store); }
void tracker_reply_free(char *reply) { free(reply); }

int tracker_dispatch(tracker_store_t *store, const char *request, size_t length,
                     char **reply, size_t *reply_length) {
    const char *route = NULL;
    char response[64];
    int count;
    (void)store;
    *reply = NULL;
    *reply_length = 0;
    if (strlen(request) != length) return -1;
    if (strcmp(request, "<REQ LIST>\n") == 0) route = "LIST";
    else if (strncmp(request, "<GET ", 5) == 0) route = "GET";
    else if (strncmp(request, "<createtracker ", 15) == 0) route = "createtracker";
    else if (strncmp(request, "<updatetracker ", 15) == 0) route = "updatetracker";
    count = route ? snprintf(response, sizeof(response), "DEV-STUB %s\n", route) :
                    snprintf(response, sizeof(response), "<fail>\n");
    if (count < 0 || (size_t)count >= sizeof(response)) return -1;
    *reply = strdup(response);
    if (*reply == NULL) return -1;
    *reply_length = (size_t)count;
    return 0;
}
