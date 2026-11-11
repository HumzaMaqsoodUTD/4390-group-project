#define _POSIX_C_SOURCE 200809L

#include "tracker_handlers.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define MAX_REQUEST 4095
#define MAX_DIRECTORY 512
#define BACKLOG 32
#define IO_TIMEOUT_SECONDS 5

static pthread_mutex_t tracker_file_mutex = PTHREAD_MUTEX_INITIALIZER;
static char tracker_directory[MAX_DIRECTORY];

typedef int (*CommandHandler)(int, const char *, const char *);

typedef struct {
    int fd;
    struct sockaddr_in address;
} ClientContext;

static void strip_line_ending(char *line)
{
    size_t length = strlen(line);
    if (length > 0 && line[length - 1] == '\n') {
        line[--length] = '\0';
    }
    if (length > 0 && line[length - 1] == '\r') {
        line[length - 1] = '\0';
    }
}

static int load_server_config(const char *path, unsigned short *port)
{
    FILE *config = fopen(path, "r");
    if (!config) {
        perror(path);
        return -1;
    }

    char port_line[32];
    int have_two_lines =
        fgets(port_line, sizeof(port_line), config) != NULL &&
        strchr(port_line, '\n') != NULL &&
        fgets(tracker_directory, sizeof(tracker_directory), config) != NULL;

    /* The directory is the last field, so EOF can end that line. */
    int directory_fits = have_two_lines &&
        (strchr(tracker_directory, '\n') != NULL || fgetc(config) == EOF);
    int read_failed = ferror(config);
    if (fclose(config) == EOF || read_failed || !directory_fits) {
        fprintf(stderr, "%s: expected a port and directory on separate lines\n", path);
        return -1;
    }

    strip_line_ending(port_line);
    if (port_line[0] == '\0' || port_line[strspn(port_line, "0123456789")] != '\0') {
        fprintf(stderr, "%s: invalid port\n", path);
        return -1;
    }

    errno = 0;
    long value = strtol(port_line, NULL, 10);
    if (errno || value < 1 || value > 65535) {
        fprintf(stderr, "%s: port must be between 1 and 65535\n", path);
        return -1;
    }

    strip_line_ending(tracker_directory);
    if (tracker_directory[0] == '\0' || strchr(tracker_directory, '\r') != NULL) {
        fprintf(stderr, "%s: invalid tracker directory\n", path);
        return -1;
    }

    *port = (unsigned short)value;
    return 0;
}

static int prepare_tracker_directory(const char *directory)
{
    if (mkdir(directory, 0755) < 0 && errno != EEXIST) {
        perror(directory);
        return -1;
    }

    struct stat info;
    if (stat(directory, &info) < 0) {
        perror(directory);
        return -1;
    }
    if (!S_ISDIR(info.st_mode)) {
        fprintf(stderr, "%s: tracker storage must be a directory\n", directory);
        return -1;
    }
    return 0;
}

int send_all(int fd, const void *data, unsigned long length)
{
    const char *buffer = data;
    while (length > 0) {
        ssize_t sent = send(fd, buffer, length, 0);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            return -1;
        }
        buffer += sent;
        length -= (unsigned long)sent;
    }
    return 0;
}

typedef enum {
    REQUEST_READY,
    REQUEST_INVALID,
    REQUEST_DISCONNECTED,
    REQUEST_IO_ERROR
} RequestStatus;

static RequestStatus receive_request(int fd, char *request)
{
    char buffer[1024];
    size_t request_length = 0;

    /* A TCP read can end anywhere in the command. Keep reading until LF. */
    for (;;) {
        ssize_t received = recv(fd, buffer, sizeof(buffer), 0);
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            return REQUEST_IO_ERROR;
        }
        if (received == 0) {
            return request_length > 0 ? REQUEST_INVALID : REQUEST_DISCONNECTED;
        }

        for (ssize_t i = 0; i < received; ++i) {
            unsigned char byte = (unsigned char)buffer[i];
            if (byte == '\n') {
                if (request_length > 0 && request[request_length - 1] == '\r') {
                    --request_length;
                }
                if (request_length == 0 || request_length > MAX_REQUEST) {
                    return REQUEST_INVALID;
                }
                request[request_length] = '\0';
                return REQUEST_READY;
            }
            if ((byte < ' ' && byte != '\r') || byte == '\x7f') {
                return REQUEST_INVALID;
            }
            if (request_length > MAX_REQUEST) {
                return REQUEST_INVALID;
            }
            request[request_length++] = (char)byte;
        }
    }
}

static CommandHandler find_command_handler(const char *request)
{
    size_t length = strlen(request);
    if (length < 3 || request[0] != '<' || request[length - 1] != '>') {
        return NULL;
    }

    /* The first bracket after the opening one must be the closing bracket. */
    const char *closing_bracket = request + length - 1;
    if (strpbrk(request + 1, "<>\r") != closing_bracket) {
        return NULL;
    }

    if (strcmp(request, "<REQ LIST>") == 0) {
        return handle_list;
    }
    if (strncmp(request, "<GET ", sizeof("<GET ") - 1) == 0) {
        return handle_get_tracker;
    }
    if (strncmp(request, "<createtracker ", sizeof("<createtracker ") - 1) == 0) {
        return handle_create_tracker;
    }
    if (strncmp(request, "<updatetracker ", sizeof("<updatetracker ") - 1) == 0) {
        return handle_update_tracker;
    }
    return NULL;
}

static int dispatch_command(int fd, const char *request, CommandHandler handler)
{
    int status = pthread_mutex_lock(&tracker_file_mutex);
    if (status != 0) {
        fprintf(stderr, "pthread_mutex_lock: %s\n", strerror(status));
        return -1;
    }

    /* Keep metadata reads and writes from overlapping. Handlers also send their replies here. */
    int result = handler(fd, request, tracker_directory);
    status = pthread_mutex_unlock(&tracker_file_mutex);
    if (status != 0) {
        fprintf(stderr, "pthread_mutex_unlock: %s\n", strerror(status));
        return -1;
    }
    return result;
}

static void *handle_peer_connection(void *argument)
{
    ClientContext client = *(ClientContext *)argument;
    free(argument);
    int fd = client.fd;

    struct timeval timeout = {.tv_sec = IO_TIMEOUT_SECONDS};
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
        perror("setsockopt client timeout");
        close(fd);
        return NULL;
    }

    /* Leave room for the optional CR and the string terminator. */
    char request[MAX_REQUEST + 2];
    RequestStatus request_status = receive_request(fd, request);
    CommandHandler handler = request_status == REQUEST_READY ? find_command_handler(request) : NULL;

    if (handler) {
        char ip[INET_ADDRSTRLEN];
        const char *address = inet_ntop(AF_INET, &client.address.sin_addr, ip, sizeof(ip));
        printf("Tracker: %s:%u %s\n", address ? address : "?",
               (unsigned)ntohs(client.address.sin_port), request);
        fflush(stdout);
        if (dispatch_command(fd, request, handler) < 0) {
            fprintf(stderr, "Tracker: request handler failed\n");
        }
    } else if (request_status == REQUEST_READY || request_status == REQUEST_INVALID) {
        /* The assignment leaves malformed-frame and unknown-command replies open. */
        static const char invalid[] = "<fail>\n";
        if (send_all(fd, invalid, sizeof(invalid) - 1) < 0) {
            perror("send invalid request reply");
        }
    } else if (request_status == REQUEST_IO_ERROR) {
        perror("receive tracker request");
    }

    close(fd);
    return NULL;
}

static int start_tracker_server(unsigned short port)
{
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        return -1;
    }

    int reuse = 1;
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr = {.s_addr = htonl(INADDR_ANY)}
    };

    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) < 0 ||
        bind(server_fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(server_fd, BACKLOG) < 0) {
        perror("start tracker listener");
        close(server_fd);
        return -1;
    }
    return server_fd;
}

static void serve_peers(int server_fd)
{
    pthread_attr_t attributes;
    int status = pthread_attr_init(&attributes);
    if (status != 0) {
        fprintf(stderr, "pthread_attr_init: %s\n", strerror(status));
        return;
    }
    status = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    if (status != 0) {
        fprintf(stderr, "pthread_attr_setdetachstate: %s\n", strerror(status));
        pthread_attr_destroy(&attributes);
        return;
    }

    for (;;) {
        struct sockaddr_in address;
        socklen_t length = sizeof(address);
        int fd = accept(server_fd, (struct sockaddr *)&address, &length);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) {
                continue;
            }
            perror("accept");
            break;
        }

        ClientContext *client = malloc(sizeof(*client));
        if (!client) {
            perror("allocate client context");
            close(fd);
            continue;
        }
        *client = (ClientContext){.fd = fd, .address = address};

        pthread_t thread;
        status = pthread_create(&thread, &attributes, handle_peer_connection, client);
        if (status != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(status));
            close(fd);
            free(client);
        }
    }
    pthread_attr_destroy(&attributes);
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        fprintf(stderr, "Usage: %s [sconfig]\n", argv[0]);
        return EXIT_FAILURE;
    }

    unsigned short port;
    const char *config_path = argc == 2 ? argv[1] : "sconfig";
    if (load_server_config(config_path, &port) < 0 ||
        prepare_tracker_directory(tracker_directory) < 0) {
        return EXIT_FAILURE;
    }

    /* A peer can disconnect before its reply. Let send report the error. */
    struct sigaction action = {.sa_handler = SIG_IGN};
    if (sigemptyset(&action.sa_mask) < 0 || sigaction(SIGPIPE, &action, NULL) < 0) {
        perror("ignore SIGPIPE");
        return EXIT_FAILURE;
    }

    int server_fd = start_tracker_server(port);
    if (server_fd < 0) {
        return EXIT_FAILURE;
    }
    printf("Tracker listening on port %u (directory: %s)\n",
           (unsigned)port, tracker_directory);
    fflush(stdout);

    serve_peers(server_fd);
    close(server_fd);
    return EXIT_FAILURE;
}
