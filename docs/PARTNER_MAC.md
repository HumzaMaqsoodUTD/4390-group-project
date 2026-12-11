# Partner's MacBook: tracker only

Unzip Humza's `CS4390_Demo_Source.zip` and open Terminal inside `CS4390_Demo`.
Connect both MacBooks to the same Wi-Fi or hotspot. No Python packages needed.
The ZIP should be generated from the repository's final `main` branch.

Before class:

```sh
make clean
make
python3 tools/test_final_demo.py
make test
ipconfig getifaddr en0
```

Tell Humza the numeric IP printed by the last command. If make is missing,
run `xcode-select --install`. If the IP is empty, find your Wi-Fi interface
with `networksetup -listallhardwareports`.

Replace TRACKER_IP below with your numeric IP, then prepare before your turn:

```sh
python3 tools/final_demo.py machine-a --host-ip TRACKER_IP --directory /tmp/cs4390-demo-a --prepare-only --skip-build
ls -la /tmp/cs4390-demo-a/tracker/torrents
cat /tmp/cs4390-demo-a/tracker/sconfig
```

When the group is ready, start this command and leave it running:

```sh
python3 tools/final_demo.py machine-a --host-ip TRACKER_IP --directory /tmp/cs4390-demo-a --skip-build
```

Tell Humza when it says `Waiting on control port`. He then starts all 13 peers
on his Mac. Allow incoming connections if macOS asks. Your Mac runs no peers.

To show the two tracker files after registration, use a second terminal:

```sh
ls -l /tmp/cs4390-demo-a/tracker/torrents
```

For another rehearsal, use a NEW path, e.g. `/tmp/cs4390-rehearsal2-a`, in both
your preparation and start commands. Do not reuse a completed/failed run.
If connections fail, use a shared phone hotspot and tell Humza your new IP.
Your Mac needs incoming TCP 38999 and 39000. Full instructions: FINAL_DEMO.md.
