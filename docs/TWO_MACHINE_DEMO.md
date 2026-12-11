# Two-machine midterm demo

Use two actual computers on a network where they can reach one another. A second
peer process, container, or VM on the same laptop is not two-machine evidence.
The launcher checks distinct machine identities and non-loopback addresses.
It does not create hardware, cloud resources, credentials, or firewall rules.

Both Linux and macOS build natively:

```sh
git switch main
git pull --ff-only origin main
make
```

## Computer A: tracker and seed

Find A's LAN IPv4 address (on this Mac, `ipconfig getifaddr en0`). Substitute it
for `A_LAN_IP`. Choose a new output directory:

```sh
python3 tools/two_machine_demo.py seed --tracker-ip A_LAN_IP --directory /tmp/p2p-demo-a
```

This starts the real tracker and upload peer, registers a binary fixture and an
empty file through manual CLI CREATE/UPDATE commands, and runs LIST. Leave it
running. Copy `/tmp/p2p-demo-a/seed-evidence.json` to Computer B while A is
running (using your usual SCP, USB, or file-sharing method).

A must accept inbound TCP 39000 (tracker) and 39001 (seed peer). B must be able
to route to A's address. Some campus/guest Wi-Fi networks isolate clients;
use a permitted network or ask the lab staff if connections are blocked.
Ports can be changed using the launcher's port arguments.

## Computer B: receiver

With a fresh output directory and the copied manifest:

```sh
python3 tools/two_machine_demo.py receive --seed-evidence /path/to/seed-evidence.json --directory /tmp/p2p-demo-b
```

The receiver runs LIST and both GET commands, checks the binary and empty file
against A's exact byte sizes and MD5 values, and checks metadata-cache cleanup.
Only a successful run writes `status: passed` to `receiver-evidence.json`.
Its host identity must differ from A's, and its local route must use a different
non-loopback IPv4 address. The manifests are supporting evidence, not a substitute
for physically using two computers.

Keep both hosts' logs and manifests. Capture screenshots showing A's actual
CREATE/UPDATE/LIST replies, B's GET/download results and hashes, and the pthread
implementation for the report. Stop A with Ctrl-C when finished.

## Preparation and current evidence

`seed --prepare-only` creates configs and fixtures without starting listeners;
it explicitly reports preparation rather than a successful transfer. `--duration`
can stop a seed smoke run after a chosen number of seconds.

The automated regression suite tests the actual tracker/store/peers on one
host, including concurrent transfers and restart recovery. During development,
this Mac had no configured SSH host or advertised SSH peer available. No second
physical machine was supplied, so physical two-machine execution remains pending.
