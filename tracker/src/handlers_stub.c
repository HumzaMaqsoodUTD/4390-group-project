#include "tracker_handlers.h"

#include <stdio.h>

/* Development replies identify the route for Person 1's TCP tests. */
static int placeholder(int fd, const char *command)
{
    char response[64];
    int length = snprintf(response, sizeof(response), "DEV-STUB %s\n", command);
    if (length < 0 || (size_t)length >= sizeof(response)) {
        return -1;
    }
    return send_all(fd, response, (unsigned long)length);
}

int handle_create_tracker(int fd, const char *request, const char *directory)
{
    (void)request;
    (void)directory;
    return placeholder(fd, "createtracker");
}

int handle_update_tracker(int fd, const char *request, const char *directory)
{
    (void)request;
    (void)directory;
    return placeholder(fd, "updatetracker");
}

int handle_list(int fd, const char *request, const char *directory)
{
    (void)request;
    (void)directory;
    return placeholder(fd, "LIST");
}

int handle_get_tracker(int fd, const char *request, const char *directory)
{
    (void)request;
    (void)directory;
    return placeholder(fd, "GET");
}
