#include "peer_config.h"
#include "peer_utils.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *trim(char *text) {
    char *end;
    while (isspace((unsigned char)*text)) {
        text++;
    }
    end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) {
        *--end = '\0';
    }
    return text;
}

static int read_lines(const char *path, char lines[][PATH_MAX], size_t wanted,
                      char *error, size_t error_size) {
    FILE *file = fopen(path, "r");
    char buffer[PATH_MAX];
    size_t count = 0;
    if (file == NULL) {
        snprintf(error, error_size, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    while (count < wanted && fgets(buffer, sizeof(buffer), file) != NULL) {
        char *value = trim(buffer);
        if (*value == '\0' || *value == '#') {
            continue;
        }
        if (strlen(value) >= PATH_MAX) {
            fclose(file);
            snprintf(error, error_size, "line too long in %s", path);
            return -1;
        }
        strcpy(lines[count++], value);
    }
    fclose(file);
    if (count != wanted) {
        snprintf(error, error_size, "%s requires %zu non-empty lines", path, wanted);
        return -1;
    }
    return 0;
}

static int parse_port(const char *text, uint16_t *port) {
    char *end = NULL;
    unsigned long value;
    errno = 0;
    value = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value == 0 || value > 65535) {
        return -1;
    }
    *port = (uint16_t)value;
    return 0;
}

int peer_config_load(peer_config_t *config, const char *config_dir,
                     char *error, size_t error_size) {
    char client_path[PATH_MAX];
    char server_path[PATH_MAX];
    char transfer_path[PATH_MAX];
    char client[3][PATH_MAX];
    char server[2][PATH_MAX];
    char *end = NULL;
    unsigned long interval;
    unsigned long delay;

    memset(config, 0, sizeof(*config));
    config->upload_workers = 32;
    if (join_path(client_path, sizeof(client_path), config_dir,
                  "clientThreadConfig.cfg") != 0 ||
        join_path(server_path, sizeof(server_path), config_dir,
                  "serverThreadConfig.cfg") != 0 ||
        join_path(transfer_path, sizeof(transfer_path), config_dir,
                  "transferConfig.cfg") != 0) {
        snprintf(error, error_size, "configuration path is too long");
        return -1;
    }
    if (read_lines(client_path, client, 3, error, error_size) != 0 ||
        read_lines(server_path, server, 2, error, error_size) != 0) {
        return -1;
    }
    if (parse_port(client[0], &config->tracker_port) != 0 ||
        parse_port(server[0], &config->listen_port) != 0) {
        snprintf(error, error_size, "configuration contains an invalid port");
        return -1;
    }
    if (strlen(client[1]) >= sizeof(config->tracker_host)) {
        snprintf(error, error_size, "tracker address is too long");
        return -1;
    }
    strcpy(config->tracker_host, client[1]);
    errno = 0;
    interval = strtoul(client[2], &end, 10);
    if (errno != 0 || end == client[2] || *end != '\0' || interval > 86400) {
        snprintf(error, error_size, "update interval must be 0..86400 seconds");
        return -1;
    }
    config->update_interval = interval == 0 ? 900U : (unsigned)interval;

    /* Optional demo/test pacing. Production peers omit this file and run at
     * full speed. Keeping the delay in a separate configuration file preserves
     * the assignment-defined three-line client and two-line server formats. */
    {
        FILE *transfer = fopen(transfer_path, "r");
        char line[64], extra[64];
        if (transfer != NULL) {
            char *value;
            if (fgets(line, sizeof(line), transfer) == NULL ||
                strchr(line, '\n') == NULL ||
                fgets(extra, sizeof(extra), transfer) != NULL) {
                fclose(transfer);
                snprintf(error, error_size,
                         "%s requires exactly one delay line", transfer_path);
                return -1;
            }
            fclose(transfer);
            value = trim(line);
            errno = 0;
            end = NULL;
            delay = strtoul(value, &end, 10);
            if (errno != 0 || end == value || *end != '\0' || delay > 60000UL) {
                snprintf(error, error_size,
                         "download delay must be 0..60000 milliseconds");
                return -1;
            }
            config->download_delay_ms = (unsigned)delay;
        } else if (errno != ENOENT) {
            snprintf(error, error_size, "cannot open %s: %s",
                     transfer_path, strerror(errno));
            return -1;
        }
    }

    {
        char path[PATH_MAX], lines[1][PATH_MAX];
        FILE *probe;
        unsigned long limit;
        if (join_path(path, sizeof(path), config_dir, "uploadConfig.cfg") != 0) return -1;
        probe = fopen(path, "r");
        if (probe != NULL) {
            fclose(probe);
            if (read_lines(path, lines, 1, error, error_size) != 0) return -1;
            errno = 0;
            limit = strtoul(lines[0], &end, 10);
            if (errno || end == lines[0] || *end || limit < 1 || limit > 1024) {
                snprintf(error, error_size, "upload worker limit must be 1..1024"); return -1;
            }
            config->upload_workers = (unsigned)limit;
        } else if (errno != ENOENT) {
            snprintf(error, error_size, "cannot open upload configuration"); return -1;
        }
    }
    if (server[1][0] == '/') {
        if (strlen(server[1]) >= sizeof(config->shared_dir)) {
            snprintf(error, error_size, "shared directory path is too long");
            return -1;
        }
        strcpy(config->shared_dir, server[1]);
    } else if (join_path(config->shared_dir, sizeof(config->shared_dir),
                         config_dir, server[1]) != 0) {
        snprintf(error, error_size, "shared directory path is too long");
        return -1;
    }
    if (join_path(config->cache_dir, sizeof(config->cache_dir),
                  config_dir, "cache") != 0) {
        snprintf(error, error_size, "cache directory path is too long");
        return -1;
    }
    if (ensure_directory(config->shared_dir, error, error_size) != 0 ||
        ensure_directory(config->cache_dir, error, error_size) != 0) {
        return -1;
    }
    return 0;
}
