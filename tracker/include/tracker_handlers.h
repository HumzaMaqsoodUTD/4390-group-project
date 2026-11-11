#ifndef TRACKER_HANDLERS_H
#define TRACKER_HANDLERS_H

/* Each handler receives the complete angle-bracketed request without CR/LF.
 * The tracker holds its metadata mutex during the call. The handler validates
 * fields and filenames, sends the protocol reply, and returns 0 on success or
 * -1 on an I/O error. The connection remains owned by the worker.
 */
int handle_create_tracker(int client_fd, const char *request, const char *directory);
int handle_update_tracker(int client_fd, const char *request, const char *directory);
int handle_list(int client_fd, const char *request, const char *directory);
int handle_get_tracker(int client_fd, const char *request, const char *directory);

/* Send all reply bytes, including across short writes. */
int send_all(int fd, const void *data, unsigned long length);

#endif
