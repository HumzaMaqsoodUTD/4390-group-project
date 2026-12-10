#include "peer_config.h"
#include "downloader.h"
#include "peer_utils.h"
#include "tracker_client.h"
#include "upload_server.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    peer_config_t config;
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    int stopping;
    unsigned active_downloads;
} updater_t;

typedef struct {
    updater_t *updater;
    char track_name[256];
} recovery_job_t;

#define PARTIAL_SEGMENT_SIZE (64U * 1024U)

typedef struct {
    uint64_t start;
    uint64_t end;
} partial_range_t;

typedef struct {
    const peer_config_t *config;
    char filename[256];
    char ip[INET_ADDRSTRLEN];
    partial_range_t *ranges;
    size_t count;
    size_t capacity;
    uint64_t advertised_end;
} partial_advertiser_t;

static void run_download(const peer_config_t *config, const char *track_name, const char *label);

static atomic_int interrupted;

static void handle_signal(int signal_number) {
    (void)signal_number;
    atomic_store(&interrupted, 1);
    download_request_stop();
}

static int routed_local_ip(const peer_config_t *config, char ip[INET_ADDRSTRLEN],
                           char *error, size_t error_size) {
    int fd = connect_tcp(config->tracker_host, config->tracker_port, error, error_size);
    if (fd < 0) {
        return -1;
    }
    if (local_ipv4_for_socket(fd, ip, INET_ADDRSTRLEN) != 0) {
        snprintf(error, error_size, "cannot determine routed local IPv4: %s",
                 strerror(errno));
        close(fd);
        return -1;
    }
    close(fd);
    return 0;
}

static int print_tracker_reply(const peer_config_t *config, const char *wire_command,
                               const char *label) {
    char *response = NULL;
    size_t length = 0;
    char error[512];
    if (tracker_send_command(config, wire_command, &response, &length,
                             NULL, 0, error, sizeof(error)) != 0) {
        fprintf(stderr, "%s failed: %s\n", label, error);
        return -1;
    }
    printf("%s reply: ", label);
    fwrite(response, 1, length, stdout);
    if (response[length - 1] != '\n') {
        putchar('\n');
    }
    free(response);
    return 0;
}

static int send_update_range(const peer_config_t *config, const char *filename,
                             uint64_t start, uint64_t end, const char *known_ip,
                             const char *prefix) {
    char discovered_ip[INET_ADDRSTRLEN];
    const char *ip = known_ip;
    char command[768];
    char error[512];
    if (ip == NULL) {
        if (routed_local_ip(config, discovered_ip, error, sizeof(error)) != 0) {
            fprintf(stderr, "%s updatetracker %s skipped: %s\n", prefix, filename, error);
            return -1;
        }
        ip = discovered_ip;
    }
    if (snprintf(command, sizeof(command),
                 "<updatetracker %s %llu %llu %s %u>\n", filename,
                 (unsigned long long)start, (unsigned long long)end, ip,
                 (unsigned)config->listen_port) >= (int)sizeof(command)) {
        fprintf(stderr, "%s updatetracker %s skipped: command too long\n", prefix, filename);
        return -1;
    }
    return print_tracker_reply(config, command, prefix);
}

static int send_update_for_file(const peer_config_t *config, const char *filename,
                                uint64_t size, const char *prefix) {
    return send_update_range(config, filename, 0, size, NULL, prefix);
}

static int remember_partial_range(partial_advertiser_t *advertiser,
                                  uint64_t start, uint64_t end) {
    size_t first = 0, last;
    while (first < advertiser->count && advertiser->ranges[first].end < start) first++;
    last = first;
    while (last < advertiser->count && advertiser->ranges[last].start <= end) {
        if (advertiser->ranges[last].start < start) start = advertiser->ranges[last].start;
        if (advertiser->ranges[last].end > end) end = advertiser->ranges[last].end;
        last++;
    }
    if (first == last && advertiser->count == advertiser->capacity) {
        size_t next = advertiser->capacity ? advertiser->capacity * 2U : 16U;
        partial_range_t *grown;
        if (next < advertiser->capacity || next > SIZE_MAX / sizeof(*grown)) return -1;
        grown = realloc(advertiser->ranges, next * sizeof(*grown));
        if (!grown) return -1;
        advertiser->ranges = grown;
        advertiser->capacity = next;
    }
    memmove(&advertiser->ranges[first + 1U], &advertiser->ranges[last],
            (advertiser->count - last) * sizeof(*advertiser->ranges));
    advertiser->ranges[first] = (partial_range_t){start, end};
    advertiser->count = advertiser->count - (last - first) + 1U;
    return 0;
}

static int advertise_completed_segment(void *opaque, int staged_fd,
                                       uint64_t start, uint64_t end) {
    partial_advertiser_t *advertiser = opaque;
    size_t i;
    uint64_t covered = advertiser->advertised_end;
    (void)staged_fd;
    if (remember_partial_range(advertiser, start, end) != 0) return -1;
    for (i = 0; i < advertiser->count; i++) {
        if (advertiser->ranges[i].start > covered) break;
        if (advertiser->ranges[i].end > covered) covered = advertiser->ranges[i].end;
    }
    while (covered - advertiser->advertised_end >= PARTIAL_SEGMENT_SIZE) {
        uint64_t segment_end = advertiser->advertised_end + PARTIAL_SEGMENT_SIZE;
        if (send_update_range(advertiser->config, advertiser->filename,
                              advertiser->advertised_end, segment_end,
                              advertiser->ip, "partial") != 0) {
            return 0; /* Retain the download; a later chunk retries this segment. */
        }
        advertiser->advertised_end = segment_end;
    }
    return 0;
}

static void update_complete_seed_files(updater_t *updater) {
    DIR *directory = opendir(updater->config.shared_dir);
    struct dirent *entry;
    if (directory == NULL) {
        fprintf(stderr, "periodic update cannot scan %s: %s\n",
                updater->config.shared_dir, strerror(errno));
        return;
    }
    while ((entry = readdir(directory)) != NULL) {
        char path[PATH_MAX];
        struct stat status;
        if (!is_safe_basename(entry->d_name) ||
            join_path(path, sizeof(path), updater->config.shared_dir, entry->d_name) != 0 ||
            lstat(path, &status) != 0 || !S_ISREG(status.st_mode)) {
            continue;
        }
        (void)send_update_for_file(&updater->config, entry->d_name,
                                   (uint64_t)status.st_size, "periodic");
    }
    closedir(directory);
}

static void *recover_download(void *opaque) {
    recovery_job_t *job = opaque;
    updater_t *updater = job->updater;
    run_download(&updater->config, job->track_name, "resume");
    free(job);
    pthread_mutex_lock(&updater->mutex);
    updater->active_downloads--;
    pthread_cond_broadcast(&updater->condition);
    pthread_mutex_unlock(&updater->mutex);
    return NULL;
}

static void resume_incomplete_downloads(updater_t *updater) {
    DIR *directory = opendir(updater->config.cache_dir);
    struct dirent *entry;
    if (directory == NULL) return;
    while ((entry = readdir(directory)) != NULL) {
        size_t length = strlen(entry->d_name);
        recovery_job_t *job;
        pthread_t thread;
        if (length <= 6 || length > 255 || !is_safe_basename(entry->d_name) ||
            strcmp(entry->d_name + length - 6, ".track") != 0) continue;
        job = malloc(sizeof(*job));
        if (job == NULL) break;
        job->updater = updater;
        strcpy(job->track_name, entry->d_name);
        pthread_mutex_lock(&updater->mutex);
        if (updater->stopping || updater->active_downloads >= 8) {
            pthread_mutex_unlock(&updater->mutex);
            free(job);
            break;
        }
        updater->active_downloads++;
        pthread_mutex_unlock(&updater->mutex);
        if (pthread_create(&thread, NULL, recover_download, job) != 0) {
            pthread_mutex_lock(&updater->mutex);
            updater->active_downloads--;
            pthread_mutex_unlock(&updater->mutex);
            free(job);
        } else {
            pthread_detach(thread);
        }
    }
    closedir(directory);
}

static void *updater_loop(void *opaque) {
    updater_t *updater = opaque;
    resume_incomplete_downloads(updater);
    pthread_mutex_lock(&updater->mutex);
    while (!updater->stopping) {
        struct timespec wake;
        int wait_result;
        clock_gettime(CLOCK_MONOTONIC, &wake);
        wake.tv_sec += updater->config.update_interval;
        do {
            wait_result = monotonic_condition_wait(&updater->condition, &updater->mutex, &wake);
        } while (!updater->stopping && wait_result == 0);
        if (updater->stopping) {
            break;
        }
        if (wait_result == ETIMEDOUT) {
            pthread_mutex_unlock(&updater->mutex);
            update_complete_seed_files(updater);
            resume_incomplete_downloads(updater);
            pthread_mutex_lock(&updater->mutex);
        }
    }
    pthread_mutex_unlock(&updater->mutex);
    return NULL;
}

static int updater_start(updater_t *updater, const peer_config_t *config) {
    memset(updater, 0, sizeof(*updater));
    updater->config = *config;
    if (pthread_mutex_init(&updater->mutex, NULL) != 0) return -1;
    if (monotonic_condition_init(&updater->condition) != 0) {
        pthread_mutex_destroy(&updater->mutex);
        return -1;
    }
    if (pthread_create(&updater->thread, NULL, updater_loop, updater) != 0) {
        pthread_cond_destroy(&updater->condition);
        pthread_mutex_destroy(&updater->mutex);
        return -1;
    }
    return 0;
}

static void updater_stop(updater_t *updater) {
    download_request_stop();
    pthread_mutex_lock(&updater->mutex);
    updater->stopping = 1;
    pthread_cond_signal(&updater->condition);
    pthread_mutex_unlock(&updater->mutex);
    pthread_join(updater->thread, NULL);
    pthread_mutex_lock(&updater->mutex);
    while (updater->active_downloads != 0) {
        pthread_cond_wait(&updater->condition, &updater->mutex);
    }
    pthread_mutex_unlock(&updater->mutex);
    pthread_cond_destroy(&updater->condition);
    pthread_mutex_destroy(&updater->mutex);
}

static void print_help(void) {
    puts("Commands:");
    puts("  createtracker filename filesize description md5 ip-address port-number");
    puts("  updatetracker filename start_bytes end_bytes ip-address port-number");
    puts("  REQ LIST");
    puts("  GET filename.track");
    puts("  download filename.track");
    puts("  seed filename description_token   (computes size, MD5, IP, and port)");
    puts("  quit");
    puts("Angle brackets are accepted; the peer always sends the required framed form.");
}

static char *trim_line(char *line) {
    char *start = line;
    char *end;
    while (isspace((unsigned char)*start)) {
        start++;
    }
    end = start + strlen(start);
    while (end > start && isspace((unsigned char)end[-1])) {
        *--end = '\0';
    }
    if (*start == '<' && end > start + 1 && end[-1] == '>') {
        start++;
        end[-1] = '\0';
    }
    return start;
}

static int send_manual(const peer_config_t *config, const char *content) {
    char wire[2048];
    const char *label = strncmp(content, "createtracker ", 14) == 0 ?
                        "createtracker" : "updatetracker";
    if (snprintf(wire, sizeof(wire), "<%s>\n", content) >= (int)sizeof(wire)) {
        fprintf(stderr, "%s command is too long\n", label);
        return -1;
    }
    return print_tracker_reply(config, wire, label);
}

static int create_seed(const peer_config_t *config, char *arguments) {
    char *space = strchr(arguments, ' ');
    char *filename = arguments;
    char *description;
    char path[PATH_MAX];
    char md5[33];
    char ip[INET_ADDRSTRLEN];
    char command[1024];
    char error[512];
    uint64_t size;
    char *cursor;
    if (space == NULL) {
        fprintf(stderr, "usage: seed filename description_token\n");
        return -1;
    }
    *space = '\0';
    description = space + 1;
    while (*description == ' ') {
        description++;
    }
    if (!is_safe_basename(filename) || *description == '\0') {
        fprintf(stderr, "seed requires a safe filename and description\n");
        return -1;
    }
    for (cursor = description; *cursor != '\0'; cursor++) {
        if (isspace((unsigned char)*cursor)) {
            *cursor = '_';
        }
    }
    if (join_path(path, sizeof(path), config->shared_dir, filename) != 0 ||
        md5_file(path, md5, &size, error, sizeof(error)) != 0 ||
        routed_local_ip(config, ip, error, sizeof(error)) != 0) {
        fprintf(stderr, "seed failed: %s\n", error);
        return -1;
    }
    if (snprintf(command, sizeof(command),
                 "<createtracker %s %llu %s %s %s %u>\n", filename,
                 (unsigned long long)size, description, md5, ip,
                 (unsigned)config->listen_port) >= (int)sizeof(command)) {
        fprintf(stderr, "seed command is too long\n");
        return -1;
    }
    return print_tracker_reply(config, command, "createtracker");
}

static void run_download(const peer_config_t *config, const char *track_name,
                         const char *label) {
    char error[512];
    download_result_t result;
    partial_advertiser_t advertiser = {.config = config};
    download_segment_callback_t callback = NULL;
    void *callback_context = NULL;
    size_t track_length = strlen(track_name);
    int status;
    if (track_length > 6 && track_length - 6 < sizeof(advertiser.filename) &&
        strcmp(track_name + track_length - 6, ".track") == 0) {
        memcpy(advertiser.filename, track_name, track_length - 6);
        advertiser.filename[track_length - 6] = '\0';
        if (routed_local_ip(config, advertiser.ip, error, sizeof(error)) == 0) {
            callback = advertise_completed_segment;
            callback_context = &advertiser;
        } else {
            fprintf(stderr, "partial sharing disabled for %s: %s\n", track_name, error);
        }
    }
    status = download_file(config, track_name, callback, callback_context,
                           &result, error, sizeof(error));
    free(advertiser.ranges);
    if (status == 1) {
        if (strcmp(label, "resume") != 0) printf("%s\n", error);
    } else if (status != 0) {
        fprintf(stderr, "%s failed: %s\n", label, error);
    } else if (send_update_for_file(config, result.filename, result.size,
                                    "completed") != 0) {
        fprintf(stderr, "download completed; tracker update will be retried periodically\n");
    }
}

static void cli_loop(const peer_config_t *config) {
    char line[2048];
    print_help();
    while (!atomic_load(&interrupted)) {
        char *command;
        fputs("peer> ", stdout);
        fflush(stdout);
        if (fgets(line, sizeof(line), stdin) == NULL) {
            break;
        }
        command = trim_line(line);
        if (*command == '\0') {
            continue;
        }
        if (strcmp(command, "quit") == 0 || strcmp(command, "exit") == 0) {
            break;
        }
        if (strcmp(command, "help") == 0) {
            print_help();
        } else if (strcmp(command, "REQ LIST") == 0) {
            char error[512];
            if (tracker_list(config, error, sizeof(error)) != 0) {
                fprintf(stderr, "REQ LIST failed: %s\n", error);
            }
        } else if (strncmp(command, "GET ", 4) == 0) {
            run_download(config, command + 4, "GET");
        } else if (strncmp(command, "download ", 9) == 0) {
            run_download(config, command + 9, "download");
        } else if (strncmp(command, "createtracker ", 14) == 0 ||
                   strncmp(command, "updatetracker ", 14) == 0) {
            (void)send_manual(config, command);
        } else if (strncmp(command, "seed ", 5) == 0) {
            (void)create_seed(config, command + 5);
        } else {
            fprintf(stderr, "unknown command; type help\n");
        }
    }
}

int main(int argc, char **argv) {
    const char *config_dir = ".";
    peer_config_t config;
    upload_server_t upload_server;
    updater_t updater;
    char error[512];
    struct sigaction action;
    if (argc == 3 && strcmp(argv[1], "--config-dir") == 0) {
        config_dir = argv[2];
    } else if (argc != 1) {
        fprintf(stderr, "usage: %s [--config-dir DIRECTORY]\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (peer_config_load(&config, config_dir, error, sizeof(error)) != 0) {
        fprintf(stderr, "configuration error: %s\n", error);
        return 1;
    }
    if (upload_server_start(&upload_server, config.listen_port,
                            config.shared_dir, config.upload_workers, error, sizeof(error)) != 0) {
        fprintf(stderr, "upload listener error: %s\n", error);
        return 1;
    }
    if (updater_start(&updater, &config) != 0) {
        fprintf(stderr, "cannot start periodic tracker updater\n");
        upload_server_stop(&upload_server);
        return 1;
    }
    printf("tracker=%s:%u update_interval=%us download_delay=%ums cache=%s\n",
           config.tracker_host, (unsigned)config.tracker_port,
           config.update_interval, config.download_delay_ms, config.cache_dir);
    cli_loop(&config);
    updater_stop(&updater);
    upload_server_stop(&upload_server);
    puts("peer stopped cleanly");
    return 0;
}
