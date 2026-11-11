# Protocol Decisions Requiring Team Agreement

## Tracker connection lifecycle

The peer opens one TCP connection per tracker command, sends one newline-terminated frame, half-closes its write side, reads until the tracker closes, and applies a five-second socket timeout. Persons 1 and 2 should confirm that every handler closes after its complete reply.

For tracker GET, the peer calculates MD5 over every byte after `<REP GET BEGIN>\n` and before the start-of-line `<REP GET END md5>` marker. This checksum verifies tracker-file content and is not the `MD5:` value of the shared file inside the metadata.

## Proposed peer chunk protocol version 1

This is not fully specified by the course PDF and requires Person 4 approval.

```text
Request: <GET filename start end>\n
Success: <DATA byte_count>\n followed by exactly byte_count raw bytes
Failure: <GET invalid>\n
```

Ranges use `[start, end)`. `end - start` must be 1 through 1,024 bytes. Filenames are safe basenames only; separators, `.` and `..`, symlinks, non-regular files, missing files, overflow, and ranges beyond the current file size are rejected. Binary payloads are length-framed and never parsed as text.

If Person 4 selects a different framing or inclusive end offset, update `peer/include/peer_protocol.h`, the upload server, the smoke client, and the integration test together.

