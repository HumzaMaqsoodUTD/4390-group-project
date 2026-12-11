# Final demo on two MacBooks

Machine A = your partner's Mac, **tracker only**.
Machine B = Humza's Mac, **all thirteen peers**.
Use identical copies of the source package and `tools/final_demo_config.json`.
Apple Silicon and Intel Macs compile the same source locally. No Python packages
or Homebrew dependencies are needed; use Python 3.9+, make, and Apple's compiler.

## What to give your partner

AirDrop `CS4390_Demo_Source.zip`, unzip it, and open Terminal inside the resulting
`CS4390_Demo` folder. Tell him to follow `docs/PARTNER_MAC.md`. This package
includes the current local changes, source, Makefiles, scripts, and tests.
It is a demo package, not the Canvas submission: the final report PDF and the
folder named after the group members must still be assembled separately.

## Build before class: both people

If using a Git clone, update the final `main` branch first:

```sh
git switch main
git pull --ff-only origin main
```

Then, from the source folder:

```sh
make clean
make
python3 tools/test_final_demo.py
make test
```

If make/clang are missing, run `xcode-select --install` first. Confirm
`python3 --version` is at least 3.9. The optional live local rehearsal is:

```sh
python3 tools/test_final_demo.py --network
```

For the full 30/90-second schedule and 80-second downloads on one Mac:

```sh
python3 tools/test_final_demo.py --full-timing
```

These local tests use real processes but explicitly mark their evidence as
non-physical. Rehearse once using the two actual MacBooks as described below.

## Connect the Macs

Use the same Wi-Fi or phone hotspot. Campus Wi-Fi may isolate clients.
On your partner's tracker Mac:

```sh
ipconfig getifaddr en0
```

If empty, use `networksetup -listallhardwareports` to find the Wi-Fi interface
and substitute it for en0. Both people replace `TRACKER_IP` below with the same
numeric address printed on the tracker Mac. Do not use 127.0.0.1 for class.

Allow incoming connections when macOS prompts. The tracker Mac uses incoming
TCP 38999 (script synchronization) and 39000 (tracker). All peer listeners
39101–39102 and 39203–39213 run locally on Humza's Mac.

## Prepare before your turn

Partner / Machine A:

```sh
python3 tools/final_demo.py machine-a --host-ip TRACKER_IP --directory /tmp/cs4390-demo-a --prepare-only --skip-build
ls -la /tmp/cs4390-demo-a/tracker/torrents
cat /tmp/cs4390-demo-a/tracker/sconfig
```

Humza / Machine B:

```sh
python3 tools/final_demo.py machine-b --machine-a-ip TRACKER_IP --directory /tmp/cs4390-demo-b --prepare-only --skip-build
ls -l /tmp/cs4390-demo-b/peer1/shared /tmp/cs4390-demo-b/peer2/shared
cat /tmp/cs4390-demo-b/peer3/clientThreadConfig.cfg
cat /tmp/cs4390-demo-b/peer3/serverThreadConfig.cfg
```

Each script prints its Mac's address. Preparation starts no processes and
creates an empty tracker folder. Peer1 has only the small file, Peer2 only the
large file, and Peers3–13 have empty shared folders. Open a second terminal on
Humza's Mac for the final folder and checksum commands.

## During your turn

Partner starts the tracker first:

```sh
python3 tools/final_demo.py machine-a --host-ip TRACKER_IP --directory /tmp/cs4390-demo-a --skip-build
```

Wait for `Waiting on control port`. Humza can check connectivity before starting:

```sh
nc -vz TRACKER_IP 39000
```

Humza then starts all the peers with one command:

```sh
python3 tools/final_demo.py machine-b --machine-a-ip TRACKER_IP --directory /tmp/cs4390-demo-b --skip-build
```

The synchronized clock begins; both original peers spawn together and register
files. The tracker Mac shows the two `.track` filenames. On a second terminal
there, show `ls -l /tmp/cs4390-demo-a/tracker/torrents` if requested.

Peers3–8 spawn at T+30 and run LIST, then GET for each file. Peers9–13 spawn
at T+90 and follow the same flow. After their large transfers start, the
original seeds stop and print `Peer1 terminated` / `Peer2 terminated`.
The console shows each received range and actual source IP/port. Complete
protocol replies and diagnostics are retained in each process's log file.

**Pacing:** Peers3–8 run at full speed and provide verified replacement copies
before T+90. Peers9–13 use the configured 2,560 ms pause between actual 1,024-byte
chunk requests per worker, making the 256 KiB large-file transfer take at least
80 seconds. This is explicit demo bandwidth simulation. The runner measures
it and rejects a duration below the minimum. It does not fabricate a completion
or merely delay a success message after an already-complete download.
Expected total runtime is approximately 175 seconds, depending on disk/network
speed. The first wave must finish before the second-wave deadline; a missed
deadline fails the run rather than silently moving the second wave.

The existing partial uploads and crash recovery are retained. This schedule's
seed handoff relies on the first wave's verified full files, rather than
assuming an arbitrary unfinished swarm possesses all bytes when seeds stop.

## Show the result on Humza's second terminal

```sh
for i in {3..13}; do echo "Peer$i"; ls -lh "/tmp/cs4390-demo-b/peer$i/shared/"; done
md5 /tmp/cs4390-demo-b/peer2/shared/large-demo.bin
md5 /tmp/cs4390-demo-b/peer13/shared/large-demo.bin
python3 tools/verify_final_demo.py --directory /tmp/cs4390-demo-b
```

The two MD5 strings must match. The launcher validates both files' sizes and
MD5s in all eleven receivers, cache cleanup, measured late-wave transfer time,
clean seed termination, and actual surviving-peer segment sources after both
seeds exit. Each Mac saves an evidence JSON; only a successful run is passed.

## Repeat without stale data

Always choose new paths for another run, e.g. `/tmp/cs4390-rehearsal2-a` and
`/tmp/cs4390-rehearsal2-b`, in both preparation and start commands. Save the
`/tmp/cs4390-demo-a` and `/tmp/cs4390-demo-b` paths for class if unused.
The runner refuses directories containing an earlier evidence manifest.
Stop both scripts with Ctrl-C if interrupted, then prepare fresh directories.
If the campus connection fails, use a shared phone hotspot and get the new IP.

## Short design answers

- The tracker stores metadata/availability; peers transfer file bytes.
- One tracker TCP command is handled per connection by a worker thread.
- Eight download workers request disjoint chunks of at most 1,024 bytes,
  prefer the newest eligible timestamp, and refresh/fall back on failures.
- Tracker content is MD5-verified before caching. Whole-file MD5 is checked
  before publication. Journals preserve durable ranges for automatic recovery.
- Partial uploads require durable, journal-covered bytes. Local checkpoint
  checksums do not replace final whole-file MD5 verification.

## Verified on December 9, 2026

The native Mac build and complete `make test` suite passed, including tracker
network/storage tests, real tracker/peer integration, download fallbacks, and
crash recovery. The source ZIP was extracted to a fresh directory, built, and
passed the preparation/output checks. A real local 13-peer run using the full
30/90-second schedule passed: all eleven receivers had matching files, both
seeds exited cleanly, and each late peer had segment-source evidence from a
survivor after seed shutdown. The five measured large transfers took
82.09–82.12 seconds. This was one Mac using loopback, explicitly marked as
non-physical evidence. Rehearse with your partner to verify the actual Wi-Fi
connection between your two MacBooks.
