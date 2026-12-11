# CS 4390 P2P Project

This repository contains the threaded tracker server, persistent tracker command handlers, peer command-line interface, verified metadata cache, threaded upload listener, parallel downloader, and durable download recovery with periodic metadata refresh.

The final implementation is maintained on the repository's default `main` branch. Use `git switch main` and `git pull --ff-only origin main` before building on either demo Mac.

See [tracker/README.md](tracker/README.md) for the shared store, wire replies, and server configuration.

Build and test on Linux or macOS:

```sh
make
make test
```

Start the tracker from its directory so it reads `sconfig` (port 39000 and
metadata directory `torrents` in the supplied example):

```sh
(cd tracker && ./tracker)
```

The default build uses the real persistent handlers. Stub replies are confined
to the networking test executable. Root `make test` includes a real tracker and
peer transfer test in addition to the separate module tests.

Run a peer with one of the three example configuration directories:

```sh
cd peer
./peer --config-dir configs/peer1
```

Before a cross-machine demo, replace `127.0.0.1` in each `clientThreadConfig.cfg` with the reachable tracker address, create the configured `shared` directory, and allow the peer listener ports through the host firewall.

In the receiving peer, run `GET filename.track` to retrieve tracker metadata and download the named file. See [peer/README.md](peer/README.md) for metadata assumptions, file verification, and integration details.

Incomplete downloads resume automatically on startup and retry at the configured
update interval. Durably verified partial segments are advertised and may be served
to other peers, and empty files are supported. See
[docs/RECOVERY_VALIDATION.md](docs/RECOVERY_VALIDATION.md) for recovery verification,
[docs/TWO_MACHINE_DEMO.md](docs/TWO_MACHINE_DEMO.md) for the four-command transfer,
and [docs/FINAL_DEMO.md](docs/FINAL_DEMO.md) for the synchronized two-Mac,
thirteen-peer final demonstration.


For the final 13-peer, two-MacBook demo, follow [docs/FINAL_DEMO.md](docs/FINAL_DEMO.md). Machine A runs only the tracker; Machine B runs all peers.
