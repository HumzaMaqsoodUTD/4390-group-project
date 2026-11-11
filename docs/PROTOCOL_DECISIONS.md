# Protocol Decisions Requiring Team Agreement

## Tracker connection lifecycle

The peer opens one TCP connection per tracker command, sends one newline-terminated frame, half-closes its write side, reads until the tracker closes, and applies a five-second socket timeout. Person 2's handlers return a complete reply buffer without accessing the socket. Person 1's worker must send that complete reply and close the connection.

For tracker GET, the peer calculates MD5 over every byte after `<REP GET BEGIN>\n` and before the start-of-line `<REP GET END md5>` marker. This checksum verifies tracker-file content and is not the `MD5:` value of the shared file inside the metadata.

## Person 2 tracker module

`tracker/include/tracker_handlers.h` supplies the dispatcher and all four named handlers. The module uses exclusive end offsets and returns the assignment's CREATE/UPDATE replies and LIST/GET success frames. Storage and peer-client compatibility are tested through local socket pairs; the test TCP fixture remains blocked in the current environment by listener-binding permissions. Person 1's production server is not yet present.

LIST/GET errors are unspecified in the assignment; the module uses `<REP LIST fail>\n` and `<REP GET fail>\n`. Unknown/malformed frames use `<unknown fail>\n`. These extensions need Person 1 agreement. Peer expiry defaults to a common 900-second interval, configurable at store creation, because the wire protocol contains no per-peer interval. Each IP/port/range tuple refreshes independently; different ranges coexist. See `tracker/README.md` for full integration and storage rules.

## Proposed peer chunk protocol version 1

This is not fully specified by the course PDF and requires Person 4 approval.

```text
Request: <GET filename start end>\n
Success: <DATA byte_count>\n followed by exactly byte_count raw bytes
Failure: <GET invalid>\n
```

Ranges use `[start, end)`. `end - start` must be 1 through 1,024 bytes. Filenames are safe basenames only; separators, `.` and `..`, symlinks, non-regular files, missing files, overflow, and ranges beyond the current file size are rejected. Binary payloads are length-framed and never parsed as text.

If Person 4 selects a different framing or inclusive end offset, update `peer/include/peer_protocol.h`, the upload server, the smoke client, and the integration test together.

