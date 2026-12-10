# Person 3 Peer

## Build and run

Requirements are Linux or macOS, a C11 compiler, POSIX sockets, pthreads, `make`, and Python 3 for tests. Production code has no third-party runtime dependency. The upload worker limit uses a mutex/condition pair and builds natively on both platforms.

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

The downloader uses up to eight workers. It divides the available ranges into requests of at most 1,024 bytes, tries the freshest eligible peer for each range first, falls back to older eligible peers, and assembles the received bytes. It checks the final size and MD5 before publishing the file and removing the cached tracker. Existing files are never overwritten: a matching complete file is verified and its cache cleaned; a differing destination is preserved with an error. Zero-byte files accept the tracker's `[0,0)` rows, make no chunk requests, and still verify MD5 and send a completion update.

For example, after the seed has registered `sample.bin`, run:

```text
REQ LIST
GET sample.bin.track
```

The verified tracker body contains `Filename:`, `Filesize:`, and `MD5:` lines, an optional `Description:` line, and peer entries in the form `IPv4:port:start:end:timestamp`. Ranges are `[start,end)` and timestamps are Unix seconds. A peer entry is fresh for twice the configured update interval, with up to five minutes of future clock skew allowed. The integrated tracker defaults to a common 900-second expiry policy; per-peer expiry negotiation is not part of the wire protocol.

Metadata refresh runs at the configured update interval, even while chunk requests are in flight, and also after source failure or expiry. Refresh uses a separate verified cache snapshot and never changes a peer list while workers use it. Completed ranges survive the refresh. A changed filename, size, or whole-file MD5 aborts that attempt. An attempt stops after repeated lack of progress; the background updater retries cached unfinished files at the configured interval.

## Restart recovery

Partial data and an append-only journal live in `shared/.downloads`. Each completed range's bytes are synced before its offset and FNV-1a integrity hash are committed and synced to the journal. Startup rechecks those bytes and schedules only missing or damaged ranges. The upload server serves a requested partial range only when the journal proves that the entire range is durably present and unchanged. The CLI coalesces these committed ranges and advertises contiguous 64 KiB segments with `updatetracker`, allowing later peers to download from peers that are still receiving the file. The existing `P2PSTATE1` journal format is preserved, and older filename/MD5-based checkpoint paths migrate automatically. A torn journal tail is trimmed. An unusable header or a different metadata identity discards the untrusted hidden partial data and starts that file again. The final whole-file MD5 is always required before publication; checksum failure invalidates the partial progress.

The peer scans cached trackers on startup and at each configured interval, with up to eight background download jobs. Per-file locks prevent a CLI request or another recovery job from writing the same state concurrently. `Ctrl-C`/termination requests stop after current socket operations and preserve committed progress. Stable `.lock` files may remain after success; partial data and journals are removed after verified publication. These tests cover process interruption and restart, not sudden hardware power-loss durability.

The optional `download_file` segment callback remains serialized and may arrive out of order. It runs only after the new range is durably journaled and receives the staging descriptor and range, valid during the callback; nonzero aborts the attempt. Restored ranges are not replayed through the callback. Local checkpoint checksums detect disk changes but do not authenticate individual remote segments. Return code `1` means another job already owns this download; `0` means complete and `-1` means failure with progress retained when usable.

## Configuration

`clientThreadConfig.cfg` has tracker port, tracker address, and update interval on three lines. An interval of `0` selects the 900-second default. `serverThreadConfig.cfg` has peer listener port and shared-directory name on two lines. Optional `transferConfig.cfg` contains a per-chunk delay in milliseconds; it defaults to zero and is used by the final-demo runner to make the large transfer visibly last at least 80 seconds. Relative shared paths resolve from the selected config directory; verified tracker files are written atomically under its `cache` directory.

Three collision-free local examples are under `configs/peer1`, `configs/peer2`, and `configs/peer3`. They use loopback only as an explicitly local example. Replace the tracker address with a reachable LAN address for the two-machine demonstration.

## Tests

```sh
make -C peer clean all test
```

The tests cover the tracker commands, automatic GET, cache cleanup, upload validation, real peer uploads, newest-peer selection/fallback, periodic metadata refresh, checksums, overwrite protection, empty files, and callbacks. Recovery tests kill a peer, restart without another GET, check that saved ranges are not downloaded again, damage saved data and journal headers/tails, and exercise timer refresh plus background retries. Root `make test` also runs the actual integrated tracker/store/peer tests.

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

The automated suite includes a two-network-namespace rehearsal, but it is not physical evidence. Do not mark the two-machine steps passed until the team performs and captures them on two computers.

[The two-machine launcher](../docs/TWO_MACHINE_DEMO.md) prepares isolated configurations,
captures the four CLI commands, verifies both a binary and empty file, and rejects
same-host evidence. A second accessible physical computer is still required.


For the final demo, optional `uploadConfig.cfg` contains the upload worker limit (1–1024; default 32). The final launcher sets it from `upload_worker_limit` in its JSON to handle concurrent 13-peer requests. See [the final demo guide](../docs/FINAL_DEMO.md) for the tracker-only / all-peers MacBook layout.
