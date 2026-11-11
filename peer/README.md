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
seed filename description_token
quit
```

The CLI adds the required angle brackets and newline. It also accepts commands already enclosed in angle brackets. `seed` is a convenience command that computes the file size and MD5, discovers the routed local IPv4 address from a tracker connection, and sends `createtracker` for a complete local file.

## Configuration

`clientThreadConfig.cfg` has tracker port, tracker address, and update interval on three lines. An interval of `0` selects the 900-second default. `serverThreadConfig.cfg` has peer listener port and shared-directory name on two lines. Relative shared paths resolve from the selected config directory; verified tracker files are written atomically under its `cache` directory.

Three collision-free local examples are under `configs/peer1`, `configs/peer2`, and `configs/peer3`. They use loopback only as an explicitly local example. Replace the tracker address with a reachable LAN address for the two-machine demonstration.

## Tests

```sh
make -C peer clean all test
```

The test uses a clearly labeled threaded mock tracker. It exercises the four tracker commands, valid and tampered metadata MD5 frames, atomic caching, four simultaneous peer requests, binary data, 1-byte and 1,024-byte chunks, a rejected 1,025-byte chunk, invalid ranges, traversal, malformed input, and an abrupt disconnect.

For a manual chunk request from another host:

```sh
python3 peer/tests/smoke_peer_upload.py PEER_IP PEER_PORT sample.bin 0 1024 --output chunk.bin
```

## Two-machine demo outline

1. Machine A starts the team tracker and a seed peer with a real file in its configured shared directory.
2. In the seed peer CLI, run `seed sample.bin demo_file`, then manually run the exact `updatetracker` form.
3. Machine B starts a peer and runs `REQ LIST`, then `GET sample.bin.track`.
4. Machine B uses the smoke client (or Person 4 downloader when integrated) to fetch legal chunks from Machine A.
5. Assemble/fetch the complete file and compare `md5sum` output on both machines.
6. Start two smoke clients at once to show concurrent worker threads.

The current automated evidence is single-host loopback testing. Do not mark the two-machine steps passed until the team performs and captures them.

