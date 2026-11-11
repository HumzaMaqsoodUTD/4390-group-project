# CS 4390 P2P Project

This repository contains the threaded tracker server, persistent tracker command handlers, peer command-line interface, verified metadata cache, threaded upload listener, and parallel downloader. Persistent download recovery remains teammate-owned work.

See [tracker/README.md](tracker/README.md) for the shared store, wire replies, and server configuration.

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

In the receiving peer, run `GET filename.track` to retrieve tracker metadata and download the named file. See [peer/README.md](peer/README.md) for metadata assumptions, file verification, and integration details.

