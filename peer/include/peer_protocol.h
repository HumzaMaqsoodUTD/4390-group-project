#ifndef PEER_PROTOCOL_H
#define PEER_PROTOCOL_H

#define PEER_PROTOCOL_VERSION 1
#define PEER_MAX_CHUNK 1024U
#define PEER_MAX_REQUEST_LINE 512U
#define PEER_INVALID_REPLY "<GET invalid>\n"

/* Proposed Person 3/Person 4 contract. Byte ranges are [start, end). */
#define PEER_GET_FORMAT "<GET %s %llu %llu>\n"
#define PEER_DATA_FORMAT "<DATA %zu>\n"

#endif

