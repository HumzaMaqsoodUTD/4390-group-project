#include "peer_utils.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

int monotonic_condition_init(pthread_cond_t *condition) {
#ifdef __APPLE__
    return pthread_cond_init(condition, NULL);
#else
    pthread_condattr_t attributes;
    int status = pthread_condattr_init(&attributes);
    if (status != 0) return status;
    status = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
    if (status == 0) status = pthread_cond_init(condition, &attributes);
    pthread_condattr_destroy(&attributes);
    return status;
#endif
}

int monotonic_condition_wait(pthread_cond_t *condition, pthread_mutex_t *mutex,
                             const struct timespec *deadline) {
#ifdef __APPLE__
    struct timespec now, remaining;
    clock_gettime(CLOCK_MONOTONIC, &now);
    remaining.tv_sec = deadline->tv_sec - now.tv_sec;
    remaining.tv_nsec = deadline->tv_nsec - now.tv_nsec;
    if (remaining.tv_nsec < 0) {
        remaining.tv_sec--;
        remaining.tv_nsec += 1000000000L;
    }
    if (remaining.tv_sec < 0) return ETIMEDOUT;
    return pthread_cond_timedwait_relative_np(condition, mutex, &remaining);
#else
    return pthread_cond_timedwait(condition, mutex, deadline);
#endif
}

typedef struct {
    uint32_t h[4];
    uint64_t bytes;
    unsigned char block[64];
    size_t used;
} md5_context_t;

static uint32_t rotate_left(uint32_t value, unsigned shift) {
    return (value << shift) | (value >> (32U - shift));
}

static uint32_t load_le32(const unsigned char *input) {
    return (uint32_t)input[0] | ((uint32_t)input[1] << 8U) |
           ((uint32_t)input[2] << 16U) | ((uint32_t)input[3] << 24U);
}

static void md5_transform(md5_context_t *context, const unsigned char block[64]) {
    static const uint32_t constants[64] = {
        0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU,
        0xf57c0fafU, 0x4787c62aU, 0xa8304613U, 0xfd469501U,
        0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
        0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U,
        0xf61e2562U, 0xc040b340U, 0x265e5a51U, 0xe9b6c7aaU,
        0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
        0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU,
        0xa9e3e905U, 0xfcefa3f8U, 0x676f02d9U, 0x8d2a4c8aU,
        0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
        0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U,
        0x289b7ec6U, 0xeaa127faU, 0xd4ef3085U, 0x04881d05U,
        0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
        0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U,
        0x655b59c3U, 0x8f0ccc92U, 0xffeff47dU, 0x85845dd1U,
        0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
        0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U
    };
    static const unsigned shifts[64] = {
        7,12,17,22, 7,12,17,22, 7,12,17,22, 7,12,17,22,
        5, 9,14,20, 5, 9,14,20, 5, 9,14,20, 5, 9,14,20,
        4,11,16,23, 4,11,16,23, 4,11,16,23, 4,11,16,23,
        6,10,15,21, 6,10,15,21, 6,10,15,21, 6,10,15,21
    };
    uint32_t words[16];
    uint32_t a = context->h[0];
    uint32_t b = context->h[1];
    uint32_t c = context->h[2];
    uint32_t d = context->h[3];
    unsigned i;
    for (i = 0; i < 16; i++) {
        words[i] = load_le32(block + i * 4U);
    }
    for (i = 0; i < 64; i++) {
        uint32_t f;
        unsigned g;
        uint32_t saved = d;
        if (i < 16) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | ((~d) & c);
            g = (5U * i + 1U) % 16U;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3U * i + 5U) % 16U;
        } else {
            f = c ^ (b | (~d));
            g = (7U * i) % 16U;
        }
        d = c;
        c = b;
        b = b + rotate_left(a + f + constants[i] + words[g], shifts[i]);
        a = saved;
    }
    context->h[0] += a;
    context->h[1] += b;
    context->h[2] += c;
    context->h[3] += d;
}

static void md5_init(md5_context_t *context) {
    context->h[0] = 0x67452301U;
    context->h[1] = 0xefcdab89U;
    context->h[2] = 0x98badcfeU;
    context->h[3] = 0x10325476U;
    context->bytes = 0;
    context->used = 0;
}

static void md5_update(md5_context_t *context, const unsigned char *data, size_t length) {
    context->bytes += length;
    while (length > 0) {
        size_t available = sizeof(context->block) - context->used;
        size_t take = length < available ? length : available;
        memcpy(context->block + context->used, data, take);
        context->used += take;
        data += take;
        length -= take;
        if (context->used == sizeof(context->block)) {
            md5_transform(context, context->block);
            context->used = 0;
        }
    }
}

static void md5_finish(md5_context_t *context, unsigned char digest[16]) {
    uint64_t bit_length = context->bytes * 8U;
    unsigned char padding[72] = {0x80};
    unsigned char length_bytes[8];
    size_t pad_length = context->used < 56 ? 56 - context->used : 120 - context->used;
    unsigned i;
    for (i = 0; i < 8; i++) {
        length_bytes[i] = (unsigned char)(bit_length >> (8U * i));
    }
    md5_update(context, padding, pad_length);
    md5_update(context, length_bytes, sizeof(length_bytes));
    for (i = 0; i < 4; i++) {
        digest[i * 4U] = (unsigned char)context->h[i];
        digest[i * 4U + 1U] = (unsigned char)(context->h[i] >> 8U);
        digest[i * 4U + 2U] = (unsigned char)(context->h[i] >> 16U);
        digest[i * 4U + 3U] = (unsigned char)(context->h[i] >> 24U);
    }
}

static void digest_hex(const unsigned char digest[16], char output[33]) {
    static const char hex[] = "0123456789abcdef";
    unsigned i;
    for (i = 0; i < 16; i++) {
        output[i * 2U] = hex[digest[i] >> 4U];
        output[i * 2U + 1U] = hex[digest[i] & 15U];
    }
    output[32] = '\0';
}

int send_all(int fd, const void *buffer, size_t length) {
    const unsigned char *cursor = buffer;
    while (length > 0) {
        ssize_t sent = send(fd, cursor, length, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent <= 0) {
            return -1;
        }
        cursor += (size_t)sent;
        length -= (size_t)sent;
    }
    return 0;
}

ssize_t recv_line_limited(int fd, char *buffer, size_t capacity) {
    size_t used = 0;
    if (capacity < 2) {
        errno = EINVAL;
        return -1;
    }
    while (used + 1 < capacity) {
        ssize_t received = recv(fd, buffer + used, 1, 0);
        if (received < 0 && errno == EINTR) {
            continue;
        }
        if (received <= 0) {
            if (received == 0 && used > 0) {
                break;
            }
            return received;
        }
        if (buffer[used++] == '\n') {
            buffer[used] = '\0';
            return (ssize_t)used;
        }
    }
    buffer[used] = '\0';
    errno = EMSGSIZE;
    return -1;
}

int set_socket_timeouts(int fd, int seconds) {
    struct timeval timeout;
    timeout.tv_sec = seconds;
    timeout.tv_usec = 0;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0) {
        return -1;
    }
    return 0;
}

int connect_tcp(const char *host, uint16_t port, char *error, size_t error_size) {
    struct addrinfo hints;
    struct addrinfo *addresses = NULL;
    struct addrinfo *current;
    char service[16];
    int fd = -1;
    int result;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(service, sizeof(service), "%u", (unsigned)port);
    result = getaddrinfo(host, service, &hints, &addresses);
    if (result != 0) {
        snprintf(error, error_size, "cannot resolve tracker %s: %s", host,
                 gai_strerror(result));
        return -1;
    }
    for (current = addresses; current != NULL; current = current->ai_next) {
        fd = socket(current->ai_family, current->ai_socktype, current->ai_protocol);
        if (fd < 0) {
            continue;
        }
        (void)set_socket_timeouts(fd, 5);
        if (connect(fd, current->ai_addr, current->ai_addrlen) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    if (fd < 0) {
        snprintf(error, error_size, "cannot connect to tracker %s:%u: %s", host,
                 (unsigned)port, strerror(errno));
    }
    return fd;
}

int local_ipv4_for_socket(int fd, char *buffer, size_t capacity) {
    struct sockaddr_storage address;
    socklen_t length = sizeof(address);
    if (getsockname(fd, (struct sockaddr *)&address, &length) != 0) {
        return -1;
    }
    if (address.ss_family != AF_INET ||
        inet_ntop(AF_INET, &((struct sockaddr_in *)&address)->sin_addr,
                  buffer, capacity) == NULL) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    return 0;
}

int is_safe_basename(const char *name) {
    const unsigned char *cursor = (const unsigned char *)name;
    if (name == NULL || *name == '\0' || strcmp(name, ".") == 0 ||
        strcmp(name, "..") == 0) {
        return 0;
    }
    while (*cursor != '\0') {
        if (*cursor == '/' || *cursor == '\\' || *cursor < 32U || *cursor == 127U) {
            return 0;
        }
        cursor++;
    }
    return 1;
}

int ensure_directory(const char *path, char *error, size_t error_size) {
    struct stat status;
    if (stat(path, &status) == 0) {
        if (S_ISDIR(status.st_mode)) {
            return 0;
        }
        snprintf(error, error_size, "%s exists but is not a directory", path);
        return -1;
    }
    if (errno != ENOENT || mkdir(path, 0755) != 0) {
        snprintf(error, error_size, "cannot create directory %s: %s", path,
                 strerror(errno));
        return -1;
    }
    return 0;
}

int join_path(char *output, size_t output_size, const char *directory, const char *name) {
    int written;
    size_t length = strlen(directory);
    const char *separator = length > 0 && directory[length - 1] == '/' ? "" : "/";
    written = snprintf(output, output_size, "%s%s%s", directory, separator, name);
    return written < 0 || (size_t)written >= output_size ? -1 : 0;
}

int md5_bytes(const unsigned char *data, size_t length, char output[33]) {
    md5_context_t context;
    unsigned char digest[16];
    md5_init(&context);
    md5_update(&context, data, length);
    md5_finish(&context, digest);
    digest_hex(digest, output);
    return 0;
}

int md5_file(const char *path, char output[33], uint64_t *size_out,
             char *error, size_t error_size) {
    unsigned char buffer[8192];
    unsigned char digest[16];
    md5_context_t context;
    uint64_t total = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(error, error_size, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    md5_init(&context);
    for (;;) {
        ssize_t count = read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count < 0) {
            snprintf(error, error_size, "cannot read %s: %s", path, strerror(errno));
            close(fd);
            return -1;
        }
        if (count == 0) {
            break;
        }
        md5_update(&context, buffer, (size_t)count);
        total += (uint64_t)count;
    }
    close(fd);
    md5_finish(&context, digest);
    digest_hex(digest, output);
    if (size_out != NULL) {
        *size_out = total;
    }
    return 0;
}
