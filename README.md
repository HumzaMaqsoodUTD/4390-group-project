# CS 4390 P2P Project

This repository contains Person 2's tracker command and metadata module plus Person 3's peer command-line interface, tracker client, verified tracker metadata cache, threaded upload listener, example configurations, and tests. The tracker listener/worker server and parallel downloader remain teammate-owned integration work.

Person 2's four handlers build as a thread-safe C library. See [tracker/README.md](tracker/README.md) for the API, exact replies, storage behavior, tests, and the integration handoff for Person 1. No production tracker server is present yet.

Build and test on Linux:

```sh
make
make test
```

Run a peer with one of the three example configuration directories:

```sh
cd peer
./peer --config-dir configs/peer1
```

Before a cross-machine demo, replace `127.0.0.1` in each `clientThreadConfig.cfg` with the reachable tracker address, create the configured `shared` directory, and allow the peer listener ports through the host firewall.

