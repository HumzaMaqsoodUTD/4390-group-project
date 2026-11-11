# Protocol Decisions Requiring Team Agreement

## Tracker connection lifecycle

The peer opens one TCP connection per tracker command, sends one newline-terminated frame, half-closes its write side, reads until the tracker closes, and applies a five-second socket timeout. Persons 1 and 2 should confirm that every handler closes after its complete reply.

For tracker GET, the peer calculates MD5 over every byte after `<REP GET BEGIN>\n` and before the start-of-line `<REP GET END md5>` marker. This checksum verifies tracker-file content and is not the `MD5:` value of the shared file inside the metadata.

## Peer chunk protocol version 1

The upload server and downloader both use this framing. The team should confirm it for integration.

```text
Request: <GET filename start end>\n
Success: <DATA byte_count>\n followed by exactly byte_count raw bytes
Failure: <GET invalid>\n
```

Ranges use `[start, end)`. `end - start` must be 1 through 1,024 bytes. Filenames are safe basenames only; separators, `.` and `..`, symlinks, non-regular files, missing files, overflow, and ranges beyond the current file size are rejected. Binary payloads are length-framed and never parsed as text.

If the team selects a different framing or inclusive end offset, update `peer/include/peer_protocol.h`, the upload server, downloader, smoke client, and integration tests together.

## Tracker metadata used by the downloader

The downloader expects `Filename:`, `Filesize:`, and `MD5:` fields, an optional `Description:` field, and peer lines formatted as `IPv4:port:start:end:timestamp`. It treats the range end as exclusive and the timestamp as Unix seconds. A peer is eligible for twice the peer's configured update interval, with up to five minutes of future clock skew. The newest eligible peer is tried first; if all candidates fail or expire, the downloader refreshes the verified metadata and retains completed ranges in memory. The actual tracker format and expiry policy still require agreement with Persons 1 and 2.

