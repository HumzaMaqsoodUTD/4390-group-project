# Protocol Decisions Requiring Team Agreement

## Tracker connection lifecycle

The peer opens one TCP connection per tracker command, sends one newline-terminated frame, half-closes its write side, reads until the tracker closes, and applies a five-second socket timeout. Person 2's handlers return a complete reply buffer without accessing the socket. Person 1's worker must send that complete reply and close the connection.

For tracker GET, the peer calculates MD5 over every byte after `<REP GET BEGIN>\n` and before the start-of-line `<REP GET END md5>` marker. This checksum verifies tracker-file content and is not the `MD5:` value of the shared file inside the metadata.

## Person 2 tracker module

`tracker/include/tracker_handlers.h` supplies the shared store, dispatcher, and all four named handlers. Workers submit one full newline-terminated frame. The module returns an allocated reply snapshot after releasing its internal lock; the worker sends it and closes the connection. No additional metadata lock is needed around dispatch or socket writes.

LIST/GET errors are unspecified in the assignment; the module uses `<REP LIST fail>\n` and `<REP GET fail>\n`. Unknown commands use `<unknown fail>\n`; malformed transport frames may receive `<fail>\n`. Peer expiry defaults to a common 900-second interval because the wire protocol contains no per-peer interval. Each IP/port/range tuple refreshes independently; different ranges coexist. See `tracker/README.md` for storage rules.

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

## Refresh and recovery

An empty file may have `[0,0)` peer rows; nonempty files may not have empty
ranges. Empty files still require whole-file MD5 verification, cache cleanup,
and a zero-length completion update.

Verified metadata is refreshed at the configured interval using a monotonic
timer, including while older requests are in flight. An immutable peer-list
snapshot remains alive until those workers finish. Filename/size/MD5 changes
are rejected during an attempt. Received ranges are durably journaled beneath
the private `.downloads` directory and rechecked on restart. Cached unfinished
downloads resume on startup and retry periodically. Only files that pass the
final whole-file MD5 are published or advertised; local chunk hashes are for
checkpoint integrity and do not authenticate incomplete remote content.

