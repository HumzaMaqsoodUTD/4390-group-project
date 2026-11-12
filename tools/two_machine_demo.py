#!/usr/bin/env python3
"""Run the real tracker/peer demo on two user-supplied machines.

Seed manifest + receiver result are evidence; preparation alone is not a pass.
No cloud resources, SSH credentials, firewall settings, or packages are created.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import ipaddress
import json
from pathlib import Path
import platform
import re
import socket
import subprocess
import time

REPO = Path(__file__).resolve().parents[1]


def machine_id():
    for path in (Path("/etc/machine-id"), Path("/var/lib/dbus/machine-id")):
        if path.is_file():
            return hashlib.sha256(path.read_bytes().strip()).hexdigest()
    if platform.system() == "Darwin":
        result = subprocess.run(["ioreg", "-rd1", "-c", "IOPlatformExpertDevice"],
                                capture_output=True, text=True, timeout=5)
        match = re.search(r'"IOPlatformUUID"\s*=\s*"([^"]+)"', result.stdout)
        if match:
            return hashlib.sha256(match[1].encode()).hexdigest()
    return hashlib.sha256(platform.node().encode()).hexdigest()


def lan_ip(value):
    address = ipaddress.IPv4Address(value)
    if address.is_loopback or address.is_unspecified or address.is_multicast:
        raise argparse.ArgumentTypeError("use the seed machine's reachable LAN IPv4 address")
    return str(address)


def write_json(path, evidence):
    temporary = path.with_name("." + path.name + ".tmp")
    temporary.write_text(json.dumps(evidence, indent=2) + "\n")
    temporary.replace(path)


def identity(role, address):
    return {"role": role, "machine_id": machine_id(), "hostname": platform.node(),
            "platform": platform.platform(), "ipv4": address,
            "timestamp_utc": datetime.now(timezone.utc).isoformat()}


def new_directory(path):
    path.mkdir(parents=True, exist_ok=False)
    return path


def peer_config(root, tracker_ip, tracker_port, listen_port):
    peer = new_directory(root / "peer")
    (peer / "shared").mkdir()
    (peer / "clientThreadConfig.cfg").write_text(f"{tracker_port}\n{tracker_ip}\n5\n")
    (peer / "serverThreadConfig.cfg").write_text(f"{listen_port}\nshared\n")
    return peer


def wait_ready(process, address, port, log_path):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and process.poll() is None:
        try:
            with socket.create_connection((address, port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError(f"listener {address}:{port} did not start:\n{log_path.read_text()}")


def seed(args):
    # A bind verifies that the supplied tracker IP belongs to this machine.
    with socket.socket() as check:
        check.bind((args.tracker_ip, 0))
    root = new_directory(args.directory)
    peer = peer_config(root, args.tracker_ip, args.tracker_port, args.peer_port)
    (root / "sconfig").write_text(f"{args.tracker_port}\n{root / 'torrents'}\n")
    payload = bytes(range(256)) * 256 + b"two-machine-demo\x00\xff"
    (peer / "shared/demo.bin").write_bytes(payload)
    (peer / "shared/empty.bin").write_bytes(b"")
    evidence = identity("seed", args.tracker_ip)
    evidence.update(status="prepared", tracker_port=args.tracker_port, peer_port=args.peer_port,
                    files={name: {"size": len(data), "md5": hashlib.md5(data).hexdigest()}
                           for name, data in [("demo.bin", payload), ("empty.bin", b"")]})
    manifest = root / "seed-evidence.json"
    write_json(manifest, evidence)
    if args.prepare_only:
        print(f"Prepared configs and fixtures: {root}\nNo transfer has been performed.")
        return
    processes = []
    try:
        with (root / "tracker.log").open("w") as tracker_log, (root / "peer.log").open("w") as peer_log:
            tracker = subprocess.Popen([str(REPO / "tracker/tracker"), str(root / "sconfig")],
                                       stdout=tracker_log, stderr=subprocess.STDOUT)
            processes.append(tracker)
            wait_ready(tracker, args.tracker_ip, args.tracker_port, root / "tracker.log")
            source = subprocess.Popen([str(REPO / "peer/peer"), "--config-dir", str(peer)],
                                      stdin=subprocess.PIPE, stdout=peer_log,
                                      stderr=subprocess.STDOUT, text=True)
            processes.append(source)
            wait_ready(source, args.tracker_ip, args.peer_port, root / "peer.log")
            commands = []
            for name, info in evidence["files"].items():
                commands.extend([
                    f"createtracker {name} {info['size']} demo {info['md5']} {args.tracker_ip} {args.peer_port}",
                    f"updatetracker {name} 0 {info['size']} {args.tracker_ip} {args.peer_port}",
                ])
            commands.append("REQ LIST")
            source.stdin.write("\n".join(commands) + "\n")
            source.stdin.flush()
            deadline = time.monotonic() + 15
            while "<REP LIST END>" not in (root / "peer.log").read_text():
                if source.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError((root / "peer.log").read_text())
                time.sleep(0.05)
            output = (root / "peer.log").read_text()
            for expected in ("<createtracker succ>", "<updatetracker demo.bin succ>",
                             "<updatetracker empty.bin succ>", "<REP LIST 2>"):
                if expected not in output:
                    raise RuntimeError(output)
            evidence["status"] = "running"
            evidence["manual_cli_commands"] = commands
            write_json(manifest, evidence)
            print(f"Seed ready at {args.tracker_ip}. Keep this running.\n"
                  f"Copy {manifest} to the second computer, then run the receiver command in docs/TWO_MACHINE_DEMO.md.\n"
                  f"Logs: {root}\nPress Ctrl-C to stop.", flush=True)
            end = time.monotonic() + args.duration if args.duration else None
            while not end or time.monotonic() < end:
                if any(process.poll() is not None for process in processes):
                    raise RuntimeError("a demo process exited; inspect the logs")
                time.sleep(0.2)
    except KeyboardInterrupt:
        pass
    finally:
        for process in reversed(processes):
            if process.poll() is None:
                try:
                    if process.stdin:
                        process.communicate("quit\n", timeout=12)
                    else:
                        process.terminate()
                        process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        evidence["status"] = "stopped"
        write_json(manifest, evidence)


def receive(args):
    source = json.loads(args.seed_evidence.read_text())
    if source.get("status") != "running" or source.get("role") != "seed":
        raise ValueError("copy the seed manifest while the seed is running")
    tracker_ip = lan_ip(source["ipv4"])
    tracker_port = source["tracker_port"]
    if not re.fullmatch(r"[0-9a-f]{64}", source.get("machine_id", "")):
        raise ValueError("invalid seed machine identity")
    if type(tracker_port) is not int or not 1 <= tracker_port <= 65535:
        raise ValueError("invalid seed tracker port")
    if source.get("machine_id") == machine_id():
        raise ValueError("the seed and receiver are the same host; use a second machine")
    for name in ("demo.bin", "empty.bin"):
        info = source["files"][name]
        if type(info["size"]) is not int or info["size"] < 0 or \
                not re.fullmatch(r"[0-9a-f]{32}", info["md5"]):
            raise ValueError("invalid fixture metadata")
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as route:
        route.connect((tracker_ip, tracker_port))
        local_ip = route.getsockname()[0]
    if local_ip == tracker_ip or ipaddress.ip_address(local_ip).is_loopback:
        raise ValueError("the transfer must cross two non-loopback machine addresses")
    root = new_directory(args.directory)
    peer = peer_config(root, tracker_ip, tracker_port, args.peer_port)
    evidence = identity("receiver", local_ip)
    evidence.update(status="failed", seed_machine_id=source["machine_id"], tracker_ip=tracker_ip,
                    manual_cli_commands=["REQ LIST", "GET demo.bin.track", "GET empty.bin.track"])
    try:
        result = subprocess.run([str(REPO / "peer/peer"), "--config-dir", str(peer)],
                                input="REQ LIST\nGET demo.bin.track\nGET empty.bin.track\nquit\n",
                                text=True, capture_output=True, timeout=120)
        output = result.stdout + result.stderr
        (root / "peer.log").write_text(output)
        if result.returncode != 0 or "<REP LIST 2>" not in output:
            raise RuntimeError("peer commands failed; inspect peer.log")
        verified = {}
        for name in ("demo.bin", "empty.bin"):
            data = (peer / "shared" / name).read_bytes()
            info = {"size": len(data), "md5": hashlib.md5(data).hexdigest()}
            if info != source["files"][name] or (peer / "cache" / (name + ".track")).exists():
                raise RuntimeError(f"integrity or cache-cleanup check failed: {name}")
            verified[name] = info
        evidence.update(status="passed", verified_files=verified)
        print(f"Two-host transfer passed; both MD5 values match. Evidence: {root}")
    finally:
        write_json(root / "receiver-evidence.json", evidence)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="role", required=True)
    source = commands.add_parser("seed")
    source.add_argument("--tracker-ip", type=lan_ip, required=True)
    source.add_argument("--tracker-port", type=int, default=39000)
    source.add_argument("--peer-port", type=int, default=39001)
    source.add_argument("--prepare-only", action="store_true")
    source.add_argument("--duration", type=float, default=0)
    target = commands.add_parser("receive")
    target.add_argument("--seed-evidence", type=Path, required=True)
    target.add_argument("--peer-port", type=int, default=39002)
    for subparser in (source, target):
        subparser.add_argument("--directory", type=Path, required=True,
                               help="new directory for isolated configs, files and logs")
    args = parser.parse_args()
    if not 1 <= args.peer_port <= 65535 or (args.role == "seed" and not 1 <= args.tracker_port <= 65535):
        parser.error("ports must be 1 through 65535")
    args.directory = args.directory.resolve()
    (seed if args.role == "seed" else receive)(args)


if __name__ == "__main__":
    main()
