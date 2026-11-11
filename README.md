# CS 4390 P2P Project

This repository currently contains the Person 3 midterm contribution: the peer command-line interface, tracker client, verified tracker metadata cache, threaded peer upload listener, example configurations, and isolated integration tests. The tracker server and parallel downloader remain teammate-owned integration work.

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

