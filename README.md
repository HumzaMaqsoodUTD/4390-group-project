# CS 4390 P2P Project

The peer includes a command-line interface, tracker client, verified metadata cache, and threaded upload listener. The tracker includes the Person 1 TCP server and dispatches the four tracker commands to a handler interface. Person 2’s metadata handlers and the parallel downloader remain to be integrated.

Build and test on Linux:

```sh
make
make test
```

Start the tracker from its directory so it can read `sconfig`. Its example
port, 39000, matches the peer configs.

```sh
(cd tracker && ./tracker)
```

The default build uses development handlers that reply with `DEV-STUB`.
See [the tracker README](tracker/README.md) for the handler interface and TCP tests.

Run a peer with one of the three example configuration directories:

```sh
cd peer
./peer --config-dir configs/peer1
```

Before a cross-machine demo, replace `127.0.0.1` in each `clientThreadConfig.cfg` with the reachable tracker address, create the configured `shared` directory, and allow the peer listener ports through the host firewall.

