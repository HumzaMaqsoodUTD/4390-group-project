# Person 3 Peer

## Build and run

Requirements are Linux, a C11 compiler, POSIX sockets, pthreads, `make`, and Python 3 for tests. Production code has no third-party runtime dependency.

```sh
make -C peer
cd peer
./peer --config-dir configs/peer1
```

The peer starts the upload listener, starts a periodic update thread, and then accepts these manual CLI commands:

```text
createtracker filename filesize description md5 ip-address port-number
updatetracker filename start_bytes end_bytes ip-address port-number
REQ LIST
GET filename.track
download filename.track
seed filename description_token
quit
```

The CLI adds the required angle brackets and newline to tracker commands. It also accepts commands already enclosed in angle brackets. `seed` is a convenience command that computes the file size and MD5, discovers the routed local IPv4 address from a tracker connection, and sends `createtracker` for a complete local file. `GET` verifies and caches tracker metadata and then starts the transfer; `download` is an equivalent convenience command.

## Downloading

The downloader uses up to eight workers. It divides the available ranges into requests of at most 1,024 bytes, tries the freshest eligible peer for each range first, falls back to older eligible peers, and assembles the received bytes. It checks the final size and MD5 before publishing the file in the shared directory and removing the cached tracker. Existing destination files are never overwritten. Downloads are staged in `shared/.downloads`, which the upload listener and periodic updater do not expose as a shared file. After a successful nonempty download, the peer sends a full-range tracker update; the periodic updater will also advertise the completed file.

For example, after the seed has registered `sample.bin`, run:

```text
REQ LIST
GET sample.bin.track
```

The downloader currently expects the verified tracker body to contain `Filename:`, `Filesize:`, and `MD5:` lines, an optional `Description:` line, and peer entries in the form `IPv4:port:start:end:timestamp`. Ranges are `[start, end)` and timestamps are Unix seconds. A peer entry is fresh for twice the configured update interval, with up to five minutes of future clock skew allowed. These metadata and expiry conventions need confirmation against the team's tracker implementation. When eligible peers fail or expire, the downloader refreshes verified tracker metadata and retains completed ranges in memory. It rejects a refreshed filename, size, or MD5 that differs from the original and stops after a refresh makes no progress.

The `download_file` interface in `include/downloader.h` accepts an optional segment-completion callback. Calls are serialized and can arrive in any order. Each callback receives the staging file descriptor and the newly written `[start, end)` range, allowing the recovery module to copy bytes or record progress. The descriptor is valid during the callback; returning a nonzero value aborts the transfer. These ranges are received data, not individually checksum-verified segments, so they must not be advertised as verified. The current downloader removes its staging file on failure and does not yet resume downloads; Person 5's recovery module must coordinate its own persisted bytes and missing-range interface before enabling resume or partial sharing.

## Configuration

`clientThreadConfig.cfg` has tracker port, tracker address, and update interval on three lines. An interval of `0` selects the 900-second default. `serverThreadConfig.cfg` has peer listener port and shared-directory name on two lines. Relative shared paths resolve from the selected config directory; verified tracker files are written atomically under its `cache` directory.

Three collision-free local examples are under `configs/peer1`, `configs/peer2`, and `configs/peer3`. They use loopback only as an explicitly local example. Replace the tracker address with a reachable LAN address for the two-machine demonstration.

## Tests

```sh
make -C peer clean all test
```

The tests use a threaded mock tracker. They cover tracker commands, automatic downloads after `GET`, cache cleanup, upload validation, a complete download from the real peer upload server, newest-peer selection and fallback, refreshed metadata during long transfers, checksum rejection, safe staging, overwrite protection, empty files, and the segment callback.

For a manual chunk request from another host:

```sh
python3 peer/tests/smoke_peer_upload.py PEER_IP PEER_PORT sample.bin 0 1024 --output chunk.bin
```

## Two-machine demo outline

1. Machine A starts the team tracker and a seed peer with a real file in its configured shared directory.
2. In the seed peer CLI, run `seed sample.bin demo_file`, then manually run the exact `updatetracker` form.
3. Machine B starts a peer and runs `REQ LIST`, then `GET sample.bin.track` to fetch and verify the complete file.
4. Compare `md5sum` output on both machines.
5. Start two smoke clients at once to show concurrent worker threads.

The current automated evidence is single-host loopback testing. Do not mark the two-machine steps passed until the team performs and captures them.

