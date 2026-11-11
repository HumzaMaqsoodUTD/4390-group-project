# Person 3 Midterm Summary

## Implemented

- Linux `make -C peer` build with strict warnings and `-pthread`.
- Assignment-format client and server configuration loading, selectable with `--config-dir`.
- Background TCP upload listener with a bounded set of detached pthread workers.
- Proposed binary-safe peer chunk framing, exclusive end offsets, `pread`, partial-write handling, a strict 1,024-byte maximum, and exact `<GET invalid>\n` failures.
- Safe-basename and `openat` plus `O_NOFOLLOW` validation that confines requests to the shared directory.
- Manual tracker commands for `createtracker`, `updatetracker`, `REQ LIST`, and `GET filename.track` using one TCP connection per command.
- Multi-receive tracker responses with socket timeouts and a 1 MiB metadata response limit.
- GET frame parsing, tracker-body MD5 verification, safe `.track` names, and atomic cache writes. The tracker-body MD5 is kept separate from the shared-file MD5 in metadata.
- Self-contained file and byte MD5 implementation, routed local IPv4 discovery, and a `seed` convenience command.
- Periodic updates that advertise complete regular files as `[0, filesize)` only.
- Local mock-tracker integration coverage and a standalone peer chunk client.

## Verified on November 10 2026

`make -C peer test` passed in Ubuntu under WSL on one host. The test observed all four tracker requests and replies against the mock tracker, cached valid metadata, rejected a tampered metadata checksum, served four concurrent binary chunks, accepted 1-byte and 1,024-byte requests, and rejected 1,025-byte, out-of-range, traversal, malformed, and abrupt-disconnect cases without terminating the peer.

## Integration contracts

- Persons 1 and 2: one command per TCP connection; close after the full response; preserve the literal tracker frames; compute the GET end MD5 over exactly the tracker body bytes.
- Person 4: review `include/peer_protocol.h` and `docs/PROTOCOL_DECISIONS.md`; the proposed peer range is `[start, end)` and the success frame is `<DATA byte_count>\n` followed by exactly that many bytes.
- Person 5: the current updater advertises only complete seed files. A later `available_ranges(filename)` source should replace that scan after verified partial ranges and restart recovery exist.

