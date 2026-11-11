# CS 4390 P2P Project

This repository contains the peer command-line interface, tracker client, verified tracker metadata cache, threaded upload listener, parallel downloader, example configurations, and local integration tests. The tracker server and persistent download recovery remain teammate-owned integration work.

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

In the receiving peer, run `download filename.track` to retrieve current tracker metadata and download the named file. See [peer/README.md](peer/README.md) for metadata assumptions, file verification, and integration details.

