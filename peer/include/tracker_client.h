#ifndef TRACKER_CLIENT_H
#define TRACKER_CLIENT_H

#include "peer_config.h"

#include <stddef.h>

#define TRACKER_MAX_RESPONSE (1024U * 1024U)

int tracker_send_command(const peer_config_t *config, const char *command,
                         char **response_out, size_t *response_length,
                         char *local_ip, size_t local_ip_size,
                         char *error, size_t error_size);
int tracker_list(const peer_config_t *config, char *error, size_t error_size);
int tracker_get_and_cache(const peer_config_t *config, const char *track_name,
                          char *error, size_t error_size);

#endif

