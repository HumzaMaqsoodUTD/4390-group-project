# CS 4390 Demo: Instructions for Both MacBooks

**Partner's MacBook:** runs only the tracker.
**Humza's MacBook:** runs all thirteen peers.

Connect both Macs to the same Wi-Fi or phone hotspot. Allow incoming connections if macOS asks. Use the same source version on both Macs.

## 1. Partner: unzip, build, and send your IP

1. Download the ZIP from Discord and unzip it.
2. Open Terminal. Type `cd ` (including the space), drag the extracted `CS4390_Demo` folder into Terminal, and press Enter.
3. Run:

```sh
make clean
make
ipconfig getifaddr en0
```

Confirm the printed IP is still `10.196.183.195`. If it changes, tell Humza and update the tracker address in the commands below.

If `make` or the compiler is missing, run `xcode-select --install`, finish the installation, then retry. If the IP command prints nothing, run `networksetup -listallhardwareports` to find the Wi-Fi interface and substitute it for `en0`.

## 2. Humza: open the project and build

Open Terminal and run:

```sh
cd ~/Documents/GitHub/4390-group-project
git switch main
git pull --ff-only origin main
make
```

**The commands below already use the correct tracker IP:**

- Partner / tracker Mac: `10.196.183.195`
- Humza / peer Mac: `10.196.182.85`

Both scripts point to the partner's tracker IP. The peer program detects Humza's local IP automatically. Do not use `127.0.0.1`.

## 3. Prepare a rehearsal

Run these before starting the timed demo. Preparation creates the correct folders and files but starts no tracker or peer processes.

### Partner runs

```sh
python3 tools/final_demo.py machine-a --host-ip 10.196.183.195 --directory /tmp/rehearsal-a --prepare-only --skip-build
```

### Humza runs

```sh
python3 tools/final_demo.py machine-b --machine-a-ip 10.196.183.195 --directory /tmp/rehearsal-b --prepare-only --skip-build
```

## 4. Start the rehearsal: one command each

### Partner starts first

```sh
python3 tools/final_demo.py machine-a --host-ip 10.196.183.195 --directory /tmp/rehearsal-a --skip-build
```

Leave it running. Tell Humza when it says **Waiting on control port**.

### Humza starts next

```sh
python3 tools/final_demo.py machine-b --machine-a-ip 10.196.183.195 --directory /tmp/rehearsal-b --skip-build
```

Leave both terminals running. The script automatically:

- Starts Peers 1 and 2 and registers their files.
- Starts Peers 3–8 at 30 seconds.
- Starts Peers 9–13 at 90 seconds, then terminates Peers 1 and 2.
- Prints LIST, GET, downloaded byte ranges, source addresses, and completion events.
- Checks both downloaded files in all eleven receivers and checks the required late-wave download duration.

Expect approximately three minutes. Both scripts should report that the demo passed.

## 5. Prepare for the actual presentation

Use **fresh directories** for class. Do this before your turn; building and preparation are outside the five-minute demonstration.

### Partner prepares

```sh
python3 tools/final_demo.py machine-a --host-ip 10.196.183.195 --directory /tmp/presentation-a --prepare-only --skip-build
```

### Humza prepares

```sh
python3 tools/final_demo.py machine-b --machine-a-ip 10.196.183.195 --directory /tmp/presentation-b --prepare-only --skip-build
```

Open any extra terminals before your turn. Be ready to show the two IP addresses, empty tracker folder, the seed files, and the configuration.

Partner can show the empty tracker folder and config:

```sh
ls -la /tmp/presentation-a/tracker/torrents
cat /tmp/presentation-a/tracker/sconfig
```

Humza can show the seed files and a peer's config:

```sh
ls -l /tmp/presentation-b/peer1/shared /tmp/presentation-b/peer2/shared
cat /tmp/presentation-b/peer3/clientThreadConfig.cfg
cat /tmp/presentation-b/peer3/serverThreadConfig.cfg
```

## 6. During the presentation: one start command each

### Partner starts the tracker

```sh
python3 tools/final_demo.py machine-a --host-ip 10.196.183.195 --directory /tmp/presentation-a --skip-build
```

### Humza starts all peers after the partner sees Waiting on control port

```sh
python3 tools/final_demo.py machine-b --machine-a-ip 10.196.183.195 --directory /tmp/presentation-b --skip-build
```

No one needs to start individual peers or type their download commands manually.

## 7. Show the finished files and matching MD5

After registration, the partner can show the two tracker files from a second terminal:

```sh
ls -l /tmp/presentation-a/tracker/torrents
```

After downloads finish, Humza shows each receiver's files:

```sh
for i in {3..13}; do echo "Peer$i"; ls -lh "/tmp/presentation-b/peer$i/shared/"; done
```

Then Humza compares the original large file with Peer 13's copy:

```sh
md5 /tmp/presentation-b/peer2/shared/large-demo.bin
md5 /tmp/presentation-b/peer13/shared/large-demo.bin
```

The checksum strings must match. An additional verification command is available:

```sh
python3 tools/verify_final_demo.py --directory /tmp/presentation-b
```

## If something fails

- Confirm both people used the partner's current IP. Switching Wi-Fi or hotspots can change it.
- Confirm the partner's script is running before Humza starts his script.
- If campus Wi-Fi blocks the connection, connect both Macs to the same phone hotspot and get the partner's IP again.
- Stop both scripts with Ctrl-C if needed.
- For another run, choose new paths in both preparation and start commands, such as `/tmp/rehearsal2-a` and `/tmp/rehearsal2-b`.
- Never reuse a directory from a completed or failed run. Fresh directories prevent stale trackers and downloaded files from affecting the demo.
