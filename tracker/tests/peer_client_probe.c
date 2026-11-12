/* Test-only adapter around Person 3's unchanged tracker client. */
#include "peer_config.h"
#include "tracker_client.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    peer_config_t config = {0};
    char error[512];
    if (argc != 4 || strlen(argv[2]) >= sizeof(config.cache_dir)) return 2;
    strcpy(config.tracker_host, "127.0.0.1");
    config.tracker_port = (uint16_t)strtoul(argv[1], NULL, 10);
    strcpy(config.cache_dir, argv[2]);
    if (tracker_list(&config, error, sizeof(error)) != 0 ||
        tracker_get_and_cache(&config, argv[3], error, sizeof(error)) != 0) {
        fprintf(stderr, "%s\n", error);
        return 1;
    }
    return 0;
}
