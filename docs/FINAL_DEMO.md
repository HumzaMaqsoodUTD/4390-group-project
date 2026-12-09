# Five-minute two-Mac final demo

`tools/final_demo.py` implements the final checklist as one synchronized run across
two physical Macs. Machine A runs the tracker and Peer1/Peer2. Machine B runs
Peer3-Peer13. The checked-in values are in `tools/final_demo_config.json`; the
runner writes the assignment-defined config files for every process before it
starts anything.

The default run does the following:

- At T+0, starts an empty tracker plus Peer1 and Peer2, creates a 4 KiB small
  fixture and a 1 MiB large fixture, then exercises `createtracker`,
  `updatetracker`, and `REQ LIST` through the real peer CLI.
- At T+30, starts Peer3-Peer8. Each runs LIST followed by GET for both files.
- At T+90, verifies all first-wave copies, starts Peer9-Peer13, and terminates
  Peer1 and Peer2 with visible confirmation.
- The second wave downloads the large file for at least 80 seconds. Its peers
  obtain data from the first wave after the original seeds stop, demonstrating
  partial/full peer sharing rather than a tracker-only copy.
- It checks the byte size and MD5 of both files in all eleven receiving peers.
  Only a fully successful run marks both evidence manifests `passed`.

## Network preparation

Use the normal LAN when both Macs are on the same network; Hamachi is unnecessary.
If the LAN isolates clients, or the Macs are on different networks, join both Macs
to the same Hamachi network and use Machine A's Hamachi IPv4 address everywhere
below. Do not mix a LAN address on one command with a Hamachi address on the other.

On each Mac, clone or pull the same commit and run:

```sh
xcode-select --install  # only if make/clang are not already installed
make clean
make
make test
```

Find the reachable address on Machine A. Wi-Fi is usually:

```sh
ipconfig getifaddr en0
```

Verify both directions before the timed run. From B, replace `A_IP`:

```sh
ping A_IP
```

Allow inbound TCP in the macOS firewall when prompted. Machine A listens on
38999, 39000, 39101, and 39102. Machine B listens on 39203 through 39213. A
campus guest network may block device-to-device traffic even when ping works;
use a permitted LAN, phone hotspot, or Hamachi fallback if the TCP connection
cannot be established.

## Rehearsal commands

Use a new output path for every attempt because the runner deliberately refuses
to reuse an evidence directory.

On Machine A, from the repository root:

```sh
python3 tools/final_demo.py machine-a \
  --host-ip A_IP \
  --directory /tmp/cs4390-final-a
```

Leave it waiting. On Machine B:

```sh
python3 tools/final_demo.py machine-b \
  --machine-a-ip A_IP \
  --directory /tmp/cs4390-final-b
```

The complete default choreography lasts about 170-180 seconds, leaving time in
the five-minute slot to show the two evidence JSON files and hashes. Keep both
terminals large enough that the peer identity, command, source address, byte
range, and completion lines are visible.

## What to show the grader

1. Both physical Macs and the reachable `A_IP` address.
2. Machine A's empty tracker directory at startup and Peer1/Peer2 create/update
   success lines.
3. Peer3-Peer8 starting at T+30 and Peer9-Peer13 at T+90, each issuing LIST and
   both GET commands.
4. The `Peer1 terminated` and `Peer2 terminated` lines after the second wave
   starts, while those downloads continue from other peers.
5. Matching hashes on one seed and one completed receiver. macOS ships `md5`:

```sh
md5 -q /tmp/cs4390-final-a/peer2/shared/large-demo.bin
md5 -q /tmp/cs4390-final-b/peer13/shared/large-demo.bin
```

6. `"status": "passed"`, distinct machine IDs/IPs, all receiver hashes, the
   seed-stop timestamp, and 80-second-or-longer durations in:

```text
/tmp/cs4390-final-a/machine-a-evidence.json
/tmp/cs4390-final-b/machine-b-evidence.json
```

Take screenshots that include the computer identity or hostname, reachable IP,
ports, commands, success replies, and both hash outputs. The manifests support
that evidence; they do not replace showing two physical machines.

## Manual four-command check

The final runner sends the required commands through the same interactive CLI
and logs each one as `COMMAND ...`. Before the timed presentation, also rehearse
typing these forms into a peer so the group can respond if the grader supplies a
manual command:

```text
createtracker filename filesize description md5 ip-address port-number
updatetracker filename 0 filesize ip-address port-number
REQ LIST
GET filename.track
```

Expected success markers are `<createtracker succ>`,
`<updatetracker filename succ>`, a bounded `<REP LIST ...>` reply, and a verified
`<REP GET END ...>` followed by automatic download. The older focused
`tools/two_machine_demo.py` launcher is useful for this shorter four-command
rehearsal without the thirteen-peer timeline.

## Development-only validation

On Linux/WSL with root access, `tools/validate_final_demo_linux.sh` creates two
isolated network namespaces and runs a shortened version of the same workflow.
This catches orchestration and routing regressions but writes
`physical_two_machine: false`; it must never be submitted as the physical proof.
