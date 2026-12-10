#ifndef PEER_CONFIG_H
#define PEER_CONFIG_H

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char tracker_host[256];
    uint16_t tracker_port;
    unsigned update_interval;
    unsigned download_delay_ms;
    unsigned upload_workers;
    uint16_t listen_port;
    char shared_dir[PATH_MAX];
    char cache_dir[PATH_MAX];
} peer_config_t;

int peer_config_load(peer_config_t *config, const char *config_dir,
                     char *error, size_t error_size);

#endif

