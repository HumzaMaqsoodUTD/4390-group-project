#!/usr/bin/env python3
"""Synchronized two-machine, thirteen-peer CS 4390 final demonstration.

Machine A owns only the tracker. Machine B owns all thirteen peers.
The control connection synchronizes the required 30-second and 90-second waves.
Only successful integrity and timing checks write a passed evidence manifest.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
from datetime import datetime, timezone
import hashlib
import ipaddress
import json
import math
from pathlib import Path
import platform
import re
import shutil
import socket
import subprocess
import sys
import threading
import time
from typing import TextIO


REPO = Path(__file__).resolve().parents[1]
DEFAULT_CONFIG = Path(__file__).with_name("final_demo_config.json")


def config_path_from_argv(argv: list[str]) -> Path:
    """Find --config before building the full parser so it can supply defaults."""
    for index, argument in enumerate(argv):
        if argument == "--config":
            if index + 1 >= len(argv):
                raise SystemExit("--config requires a path")
            return Path(argv[index + 1]).expanduser().resolve()
        if argument.startswith("--config="):
            return Path(argument.split("=", 1)[1]).expanduser().resolve()
    return DEFAULT_CONFIG


def load_demo_config(path: Path) -> dict:
    try:
        values = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as error:
        raise SystemExit(f"cannot read demo config {path}: {error}") from error
    required = {
        "control_port", "tracker_port", "seed_peer_base",
        "machine_b_peer_base", "update_interval_seconds", "small_file_name",
        "large_file_name", "small_file_bytes", "large_file_bytes",
        "wave1_at_seconds", "wave2_at_seconds", "minimum_large_seconds",
        "wave2_chunk_delay_ms", "connect_timeout_seconds",
        "control_timeout_seconds", "upload_worker_limit",
    }
    if not isinstance(values, dict):
        raise SystemExit(f"demo config must contain one JSON object: {path}")
    missing = required - values.keys()
    if missing:
        raise SystemExit(f"demo config missing fields: {', '.join(sorted(missing))}")
    for field in ("control_port", "tracker_port", "seed_peer_base",
                  "machine_b_peer_base"):
        try:
            values[field] = port(str(values[field]))
        except (ValueError, argparse.ArgumentTypeError) as error:
            raise SystemExit(f"invalid {field} in {path}: {error}") from error
    for field in ("upload_worker_limit", "update_interval_seconds", "small_file_bytes", "large_file_bytes",
                  "wave2_chunk_delay_ms"):
        if type(values[field]) is not int:
            raise SystemExit(f"{field} in {path} must be an integer")
    for field in ("wave1_at_seconds", "wave2_at_seconds", "minimum_large_seconds",
                  "connect_timeout_seconds", "control_timeout_seconds"):
        if type(values[field]) not in (int, float) or not math.isfinite(values[field]):
            raise SystemExit(f"{field} in {path} must be numeric")
    for field in ("small_file_name", "large_file_name"):
        name = values[field]
        if (not isinstance(name, str) or not name or Path(name).name != name or
                name in {".", ".."} or len(name.encode()) > 249 or
                any(char.isspace() or char in "<>/\\" for char in name)):
            raise SystemExit(f"{field} in {path} must be a plain filename")
    if not 1 <= values["upload_worker_limit"] <= 1024:
        raise SystemExit("upload_worker_limit must be 1..1024")
    if values["small_file_name"] == values["large_file_name"]:
        raise SystemExit("small and large files must have distinct names")
    if not 1 <= values["update_interval_seconds"] <= 86400:
        raise SystemExit("update_interval_seconds must be 1..86400")
    if not 1 <= values["small_file_bytes"] < values["large_file_bytes"] <= 1073741824:
        raise SystemExit("file sizes must satisfy 0 < small < large <= 1 GiB")
    if not 0 < values["wave1_at_seconds"] < values["wave2_at_seconds"]:
        raise SystemExit("wave timings must satisfy 0 < first < second")
    if not 0 <= values["wave2_chunk_delay_ms"] <= 60000:
        raise SystemExit("wave2_chunk_delay_ms must be 0..60000")
    if values["minimum_large_seconds"] < 0 or min(values["connect_timeout_seconds"], values["control_timeout_seconds"]) <= 0:
        raise SystemExit("invalid duration or timeout")
    peer_ports = [values["seed_peer_base"], values["seed_peer_base"] + 1] + list(range(values["machine_b_peer_base"], values["machine_b_peer_base"] + 11))
    if max(peer_ports) > 65535 or len(set(peer_ports)) != 13 or values["control_port"] == values["tracker_port"]:
        raise SystemExit("port ranges overlap or exceed 65535")
    return values


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def machine_id() -> str:
    for path in (Path("/etc/machine-id"), Path("/var/lib/dbus/machine-id")):
        if path.is_file():
            return hashlib.sha256(path.read_bytes().strip()).hexdigest()
    if platform.system() == "Darwin":
        result = subprocess.run(
            ["ioreg", "-rd1", "-c", "IOPlatformExpertDevice"],
            capture_output=True, text=True, timeout=5, check=False,
        )
        import re
        match = re.search(r'"IOPlatformUUID"\s*=\s*"([^"]+)"', result.stdout)
        if match:
            return hashlib.sha256(match.group(1).encode()).hexdigest()
    return hashlib.sha256(platform.node().encode()).hexdigest()


def ipv4(value: str) -> str:
    address = ipaddress.IPv4Address(value)
    if address.is_unspecified or address.is_multicast:
        raise argparse.ArgumentTypeError("use a reachable, non-loopback IPv4 address")
    return str(address)


def port(value: str) -> int:
    parsed = int(value)
    if not 1 <= parsed <= 65535:
        raise argparse.ArgumentTypeError("port must be 1..65535")
    return parsed


def new_directory(path: Path) -> Path:
    path = path.expanduser().resolve()
    path.mkdir(parents=True, exist_ok=False)
    return path


def atomic_json(path: Path, data: dict) -> None:
    temporary = path.with_name("." + path.name + ".tmp")
    temporary.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n")
    temporary.replace(path)


class FailureEvidence:
    """Turn an in-progress manifest into durable failed evidence on any exit error."""

    def __init__(self, path: Path, evidence: dict) -> None:
        self.path = path
        self.evidence = evidence

    def __enter__(self) -> "FailureEvidence":
        return self

    def __exit__(self, exception_type, exception, traceback) -> bool:
        del exception_type, traceback
        if exception is not None:
            self.evidence["status"] = "failed"
            self.evidence["error"] = str(exception) or exception.__class__.__name__
            self.evidence["completed_utc"] = utc_now()
            atomic_json(self.path, self.evidence)
        return False


def file_md5(path: Path) -> str:
    digest = hashlib.md5()
    with path.open("rb") as stream:
        while block := stream.read(1024 * 1024):
            digest.update(block)
    return digest.hexdigest()


def write_fixture(path: Path, size: int, label: bytes) -> None:
    pattern = hashlib.sha256(label).digest() + bytes(range(256))
    remaining = size
    with path.open("wb") as stream:
        while remaining:
            block = pattern[: min(remaining, len(pattern))]
            stream.write(block)
            remaining -= len(block)


def build() -> None:
    print("[SETUP] Building tracker and peer", flush=True)
    subprocess.run(["make", "clean"], cwd=REPO, check=True)
    subprocess.run(["make", "-j2"], cwd=REPO, check=True)


def wait_port(host: str, number: int, timeout: float = 15.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with socket.create_connection((host, number), timeout=0.2):
                return
        except OSError:
            time.sleep(0.05)
    raise TimeoutError(f"listener did not become reachable: {host}:{number}")


def routed_ip(destination: str, port_number: int) -> str:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as route:
        route.connect((destination, port_number))
        return route.getsockname()[0]


class Timeline:
    def __init__(self) -> None:
        self.start: float | None = None

    def begin(self, already_elapsed: float = 0.0) -> None:
        self.start = time.monotonic() - already_elapsed

    def elapsed(self) -> float | None:
        return None if self.start is None else time.monotonic() - self.start

    def stamp(self) -> str:
        elapsed = self.elapsed()
        return "SETUP" if elapsed is None else f"T+{elapsed:06.2f}s"

    def sleep_until(self, seconds: float) -> None:
        if self.start is None:
            raise RuntimeError("timeline has not started")
        remaining = self.start + seconds - time.monotonic()
        if remaining > 0:
            time.sleep(remaining)


class ManagedProcess:
    def __init__(self, label: str, command: list[str], log_path: Path,
                 timeline: Timeline, stdin: bool = True) -> None:
        self.label = label
        self.timeline = timeline
        self.log_path = log_path
        self.lines: list[tuple[float, str]] = []
        self.create_command: str | None = None
        self.condition = threading.Condition()
        self.log: TextIO = log_path.open("w", buffering=1)
        self.process = subprocess.Popen(
            command,
            stdin=subprocess.PIPE if stdin else subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1,
        )
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self) -> None:
        assert self.process.stdout is not None
        for raw in self.process.stdout:
            text = raw.rstrip("\n")
            seen = time.monotonic()
            rendered = f"[{self.timeline.stamp()}] [{self.label}] {text}"
            self.log.write(rendered + "\n")
            visible = self.visible_line(text)
            if visible:
                print(visible, flush=True)
            with self.condition:
                self.lines.append((seen, text))
                self.condition.notify_all()
        with self.condition:
            self.condition.notify_all()

    def visible_line(self, text: str) -> str | None:
        """Keep complete diagnostics in logs; display only actual demo events."""
        if self.label == "Tracker":
            return f"Tracker: {text}" if "failed" in text.lower() or "error" in text.lower() else None
        if "<createtracker succ>" in text and self.create_command:
            return f"{self.label}: {self.create_command}"
        marker = "download segment: "
        if marker in text:
            fields = text.split(marker, 1)[1].split()
            if len(fields) == 5:
                start, end, filename, host, port_number = fields
                return f"{self.label} downloading {start} to {end} bytes of {filename} from {host} {port_number}"
        if "download complete:" in text:
            filename = Path(text.split("download complete:", 1)[1].strip().split(" (", 1)[0]).name
            return f"{self.label}: File {filename} download complete"
        if any(token in text.lower() for token in ("failed", "error:", "cannot ", "disabled", " ferr>", " fail>")):
            return f"{self.label}: {text}"
        return None

    def send(self, *commands: str) -> None:
        if self.process.stdin is None:
            raise RuntimeError(f"{self.label} has no command input")
        for command in commands:
            self.log.write(f"[{self.timeline.stamp()}] [{self.label}] COMMAND {command}\n")
            if command.startswith("createtracker "):
                self.create_command = command
            elif command == "REQ LIST":
                print(f"{self.label}: LIST", flush=True)
            elif command.startswith("GET "):
                print(f"{self.label}: {command}", flush=True)
            self.process.stdin.write(command + "\n")
        self.process.stdin.flush()

    def wait_for(self, *tokens: str, timeout: float = 30.0) -> float:
        deadline = time.monotonic() + timeout
        cursor = 0
        with self.condition:
            while True:
                for seen, line in self.lines[cursor:]:
                    if all(token in line for token in tokens):
                        return seen
                cursor = len(self.lines)
                if self.process.poll() is not None:
                    raise RuntimeError(
                        f"{self.label} exited before output containing {tokens}; "
                        f"see {self.log_path}"
                    )
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError(
                        f"timed out waiting for {self.label} output {tokens}; "
                        f"see {self.log_path}"
                    )
                self.condition.wait(min(remaining, 0.2))

    def stop(self, graceful: bool = True) -> None:
        if self.process.poll() is None and graceful and self.process.stdin is not None:
            try:
                self.send("quit")
                self.process.wait(timeout=12)
            except (BrokenPipeError, subprocess.TimeoutExpired):
                pass
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=8)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=5)
        self.reader.join(timeout=2)
        self.log.close()
        if self.process.stdout is not None:
            self.process.stdout.close()
        if self.process.stdin is not None:
            self.process.stdin.close()


def write_peer_config(root: Path, tracker_ip: str, tracker_port: int,
                      listen_port: int, update_interval: int,
                      delay_ms: int) -> Path:
    root.mkdir()
    (root / "shared").mkdir()
    (root / "clientThreadConfig.cfg").write_text(
        f"{tracker_port}\n{tracker_ip}\n{update_interval}\n"
    )
    (root / "serverThreadConfig.cfg").write_text(f"{listen_port}\nshared\n")
    (root / "transferConfig.cfg").write_text(f"{delay_ms}\n")
    return root


def send_json(stream: TextIO, message: dict) -> None:
    stream.write(json.dumps(message, separators=(",", ":")) + "\n")
    stream.flush()


def receive_json(stream: TextIO) -> dict:
    line = stream.readline()
    if not line:
        raise ConnectionError("demo control connection closed")
    message = json.loads(line)
    if not isinstance(message, dict):
        raise ValueError("invalid control message")
    return message


def connect_with_retry(host: str, control_port: int, timeout: float) -> socket.socket:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            return socket.create_connection((host, control_port), timeout=5)
        except OSError:
            time.sleep(0.5)
    raise TimeoutError(f"cannot reach Machine A control port {host}:{control_port}")


@dataclass
class DemoFile:
    name: str
    size: int
    md5: str


def stop_all(processes: list[ManagedProcess]) -> None:
    for process in reversed(processes):
        try:
            process.stop(graceful=process.process.stdin is not None)
        except Exception as error:  # Best-effort cleanup after preserving primary failure.
            print(f"[CLEANUP] {process.label}: {error}", file=sys.stderr)


def expected_files(config: dict) -> dict[str, DemoFile]:
    result = {}
    for key in ("small", "large"):
        pattern = hashlib.sha256(f"CS4390-{key}-file".encode()).digest() + bytes(range(256))
        digest = hashlib.md5()
        remaining = config[f"{key}_file_bytes"]
        while remaining:
            block = pattern[:min(remaining, len(pattern))]
            digest.update(block)
            remaining -= len(block)
        result[key] = DemoFile(config[f"{key}_file_name"], config[f"{key}_file_bytes"], digest.hexdigest())
    return result


def prepare_directory(args: argparse.Namespace, role: str) -> Path:
    """Resume only an unused preparation belonging to this exact configuration."""
    root = args.directory.expanduser().resolve()
    configuration = load_demo_config(args.config)
    address = args.host_ip if role == "machine-a" else args.machine_a_ip
    preparation = {"role": role, "tracker_ip": address, "config": configuration}
    marker = root / "preparation.json"
    if root.exists():
        if (not marker.is_file() or json.loads(marker.read_text()) != preparation or
                (root / f"{role}-evidence.json").exists()):
            raise RuntimeError(f"{root} is already used or has different settings; choose a new --directory")
        return root
    root.mkdir(parents=True)
    atomic_json(marker, preparation)
    if role == "machine-a":
        tracker_root = root / "tracker"
        tracker_root.mkdir()
        (tracker_root / "torrents").mkdir()
        (tracker_root / "sconfig").write_text(f"{args.tracker_port}\n{tracker_root / 'torrents'}\n")
    else:
        files = expected_files(configuration)
        for number in range(1, 14):
            listen_port = (configuration["seed_peer_base"] + number - 1 if number <= 2 else
                           configuration["machine_b_peer_base"] + number - 3)
            peer_root = write_peer_config(root / f"peer{number}", address,
                                          configuration["tracker_port"], listen_port,
                                          configuration["update_interval_seconds"],
                                          configuration["wave2_chunk_delay_ms"] if number >= 9 else 0)
            (peer_root / "uploadConfig.cfg").write_text(f"{configuration['upload_worker_limit']}\n")
            if number <= 2:
                key = "small" if number == 1 else "large"
                write_fixture(peer_root / "shared" / files[key].name, files[key].size,
                              f"CS4390-{key}-file".encode())
    return root


def run_machine_a(args: argparse.Namespace) -> None:
    root = prepare_directory(args, "machine-a")
    torrents = root / "tracker" / "torrents"
    if any(torrents.iterdir()):
        raise RuntimeError(f"tracker folder must be empty: {torrents}")
    print(f"Tracker Mac IP: {args.host_ip}\nEmpty tracker folder: {torrents}", flush=True)
    if args.prepare_only:
        print(f"Prepared. Show config with: cat {root / 'tracker/sconfig'}")
        return
    if not args.skip_build:
        build()
    evidence_path = root / "machine-a-evidence.json"
    evidence = {
        "status": "running", "role": "machine-a", "started_utc": utc_now(),
        "machine_id": machine_id(), "hostname": platform.node(),
        "platform": platform.platform(), "host_ip": args.host_ip,
        "physical_two_machine": not args.development_same_host,
    }
    atomic_json(evidence_path, evidence)
    timeline = Timeline()
    processes: list[ManagedProcess] = []
    with FailureEvidence(evidence_path, evidence):
        try:
            with socket.socket() as listener:
                listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                listener.bind((args.host_ip, args.control_port))
                listener.listen(1)
                tracker = ManagedProcess("Tracker", [str(REPO / "tracker/tracker"), str(root / "tracker/sconfig")],
                                         root / "tracker.log", timeline, stdin=False)
                processes.append(tracker)
                wait_port(args.host_ip, args.tracker_port)
                print(f"Waiting on control port {args.host_ip}:{args.control_port}. Start the peer script on the other Mac.", flush=True)
                connection, address = listener.accept()
                with connection, connection.makefile("rw", buffering=1) as control:
                    connection.settimeout(args.control_timeout)
                    hello = receive_json(control)
                    if hello.get("type") != "HELLO" or (hello.get("machine_id") == evidence["machine_id"] and
                            not (args.development_same_host and hello.get("development_same_host"))):
                        raise RuntimeError("Machine B must be a distinct physical computer")
                    evidence["machine_b"] = hello
                    configuration = load_demo_config(args.config)
                    if hello.get("config") != configuration:
                        raise RuntimeError("Both Macs must use the identical final_demo_config.json")
                    timeline.begin()
                    send_json(control, {"type": "START", "tracker_ip": args.host_ip,
                                        "machine_id": evidence["machine_id"], "config": configuration})
                    while True:
                        message = receive_json(control)
                        if message.get("type") == "SEEDED":
                            expected = sorted(configuration[f"{key}_file_name"] + ".track" for key in ("small", "large"))
                            actual = sorted(p.name for p in torrents.iterdir())
                            if actual != expected:
                                raise RuntimeError(f"unexpected tracker files: {actual}")
                            print("Tracker created: " + ", ".join(actual), flush=True)
                            send_json(control, {"type": "TRACKERS_VERIFIED"})
                        elif message.get("type") == "COMPLETE":
                            if message.get("status") != "passed":
                                raise RuntimeError("Peer machine reported a failed run")
                            evidence.update(status="passed", machine_b_result=message, completed_utc=utc_now())
                            atomic_json(evidence_path, evidence)
                            send_json(control, {"type": "ACK", "status": "passed"})
                            break
                        elif message.get("type") == "ABORT":
                            raise RuntimeError(str(message.get("error", "Peer machine aborted")))
                        else:
                            raise RuntimeError("Unexpected demo control message")
        finally:
            stop_all(processes)
    print(f"Demo passed. Evidence: {evidence_path}")


def verify_receiver_files(peer_root: Path, files: dict[str, DemoFile]) -> dict:
    verified = {}
    for key, expected in files.items():
        path = peer_root / "shared" / expected.name
        if not path.is_file():
            raise RuntimeError(f"missing completed file: {path}")
        actual = {"size": path.stat().st_size, "md5": file_md5(path)}
        if actual != {"size": expected.size, "md5": expected.md5}:
            raise RuntimeError(f"integrity failure for {path}: {actual}")
        if (peer_root / "cache" / (expected.name + ".track")).exists():
            raise RuntimeError(f"completed tracker cache was not removed: {path}")
        verified[key] = actual
    return verified


def run_machine_b(args: argparse.Namespace) -> None:
    config = load_demo_config(args.config)
    root = prepare_directory(args, "machine-b")
    files = expected_files(config)
    for number in range(1, 14):
        shared = root / f"peer{number}" / "shared"
        actual = sorted(p.name for p in shared.iterdir())
        expected = [files["small" if number == 1 else "large"].name] if number <= 2 else []
        if actual != expected:
            raise RuntimeError(f"unexpected files in {shared}; use a fresh demo directory")
    local_ip = routed_ip(args.machine_a_ip, args.control_port)
    print(f"Peer Mac IP: {local_ip}\nPeer folders: {root}/peer1 through peer13", flush=True)
    if args.prepare_only:
        print(f"Prepared. Show config with: cat {root / 'peer3/clientThreadConfig.cfg'}")
        return
    if not args.skip_build:
        build()
    if not args.development_same_host and (local_ip == args.machine_a_ip or ipaddress.ip_address(local_ip).is_loopback):
        raise RuntimeError("Use distinct non-loopback addresses on the two Macs")
    evidence_path = root / "machine-b-evidence.json"
    evidence = {
        "status": "running", "role": "machine-b", "started_utc": utc_now(),
        "machine_id": machine_id(), "hostname": platform.node(), "platform": platform.platform(),
        "local_ip": local_ip, "machine_a_ip": args.machine_a_ip,
        "physical_two_machine": not args.development_same_host,
        "config": config,
    }
    atomic_json(evidence_path, evidence)
    processes: list[ManagedProcess] = []
    receivers: dict[int, tuple[ManagedProcess, Path, float]] = {}
    seeds: list[ManagedProcess] = []
    timeline = Timeline()
    with FailureEvidence(evidence_path, evidence):
        try:
            connection = connect_with_retry(args.machine_a_ip, args.control_port, args.connect_timeout)
            with connection, connection.makefile("rw", buffering=1) as control:
                connection.settimeout(args.control_timeout)
                try:
                    send_json(control, {"type": "HELLO", "machine_id": evidence["machine_id"],
                                        "hostname": evidence["hostname"], "ipv4": local_ip,
                                        "development_same_host": args.development_same_host, "config": config})
                    session = receive_json(control)
                    if session.get("type") != "START" or session.get("config") != config:
                        raise RuntimeError("Invalid or mismatched tracker session")
                    timeline.begin()

                    def launch(number: int) -> ManagedProcess:
                        peer_root = root / f"peer{number}"
                        peer = ManagedProcess(f"Peer{number}",
                                              [str(REPO / "peer/peer"), "--config-dir", str(peer_root)],
                                              root / f"peer{number}.log", timeline)
                        processes.append(peer)
                        return peer

                    # Spawn both seeds before waiting for either listener.
                    for number in (1, 2):
                        seeds.append(launch(number))
                    for number, seed in enumerate(seeds, 1):
                        listen_port = config["seed_peer_base"] + number - 1
                        wait_port("127.0.0.1", listen_port)
                        key = "small" if number == 1 else "large"
                        item = files[key]
                        seed.send(f"createtracker {item.name} {item.size} {key}_demo {item.md5} {local_ip} {listen_port}")
                    for seed in seeds:
                        seed.wait_for("<createtracker succ>")
                    send_json(control, {"type": "SEEDED"})
                    if receive_json(control).get("type") != "TRACKERS_VERIFIED":
                        raise RuntimeError("Tracker did not verify its two metadata files")

                    def start_wave(numbers: range) -> None:
                        # Spawn the whole wave first; startup checks do not serialize launches.
                        launched = [(number, launch(number)) for number in numbers]
                        for number, peer in launched:
                            peer_root = root / f"peer{number}"
                            wait_port("127.0.0.1", config["machine_b_peer_base"] + number - 3)
                            peer.send("REQ LIST", f"GET {files['small'].name}.track", f"GET {files['large'].name}.track")
                        for number, peer in launched:
                            started = peer.wait_for("download started:", files["large"].name, timeout=15)
                            receivers[number] = (peer, root / f"peer{number}", started)

                    timeline.sleep_until(config["wave1_at_seconds"])
                    wave1_at = timeline.elapsed()
                    start_wave(range(3, 9))
                    # Check the first wave before the second-wave deadline. Do not
                    # silently postpone the T+90 launch to wait for missing files.
                    wave1_verified = {}
                    for number in range(3, 9):
                        peer, peer_root, _ = receivers[number]
                        available = config["wave2_at_seconds"] - (timeline.elapsed() or 0)
                        peer.wait_for("download complete:", files["large"].name, timeout=max(0.01, available))
                        peer.wait_for("<updatetracker", files["large"].name, "succ>", timeout=5)
                        wave1_verified[f"peer{number}"] = verify_receiver_files(peer_root, files)
                    if (timeline.elapsed() or 0) > config["wave2_at_seconds"]:
                        raise RuntimeError("First wave missed the second-wave deadline; do not claim a timing pass")
                    timeline.sleep_until(config["wave2_at_seconds"])
                    wave2_at = timeline.elapsed()
                    start_wave(range(9, 14))
                    # Every late peer has started its large transfer before seeds stop.
                    for number, seed in enumerate(seeds, 1):
                        seed.stop()
                        if seed.process.returncode != 0:
                            raise RuntimeError(f"Peer{number} did not terminate cleanly")
                        print(f"Peer{number} terminated", flush=True)
                    stopped_at = timeline.elapsed()
                    durations, wave2_verified, sources = {}, {}, {}
                    for number in range(9, 14):
                        peer, peer_root, started = receivers[number]
                        completed = peer.wait_for("download complete:", files["large"].name,
                                                  timeout=config["minimum_large_seconds"] + 120)
                        # A complete file is printed before run_download sends its
                        # final tracker update. Keep the tracker alive until every
                        # late peer has received that acknowledgement.
                        peer.wait_for("<updatetracker", files["large"].name, "succ>", timeout=15)
                        duration = completed - started
                        if duration < config["minimum_large_seconds"]:
                            raise RuntimeError(f"Peer{number} large download took only {duration:.2f}s")
                        durations[f"peer{number}"] = duration
                        wave2_verified[f"peer{number}"] = verify_receiver_files(peer_root, files)
                        # Require actual segment evidence from a surviving peer after
                        # both seeds exited, rather than merely checking final hashes.
                        seed_ports = {str(config["seed_peer_base"]), str(config["seed_peer_base"] + 1)}
                        with peer.condition:
                            rows = [(seen, line) for seen, line in peer.lines if "download segment:" in line]
                        after_stop = [line for seen, line in rows if seen - timeline.start >= stopped_at and
                                      line.split()[-1] not in seed_ports]
                        if not after_stop:
                            raise RuntimeError(f"Peer{number} has no surviving-peer segment evidence after seed shutdown")
                        sources[f"peer{number}"] = sorted({line.split()[-1] for line in after_stop})
                    evidence.update(status="awaiting-machine-a-ack", wave1_verified=wave1_verified,
                                    wave2_verified=wave2_verified, large_download_seconds=durations,
                                    sources_after_seed_stop=sources, wave1_started_at_seconds=wave1_at,
                                    wave2_started_at_seconds=wave2_at, seeds_stopped_at_seconds=stopped_at)
                    atomic_json(evidence_path, evidence)
                    send_json(control, {"type": "COMPLETE", "status": "passed",
                                        "minimum_large_seconds": min(durations.values()),
                                        "seeds_stopped_at_seconds": stopped_at})
                    if receive_json(control).get("status") != "passed":
                        raise RuntimeError("Tracker did not acknowledge completion")
                    evidence.update(status="passed", completed_utc=utc_now())
                    atomic_json(evidence_path, evidence)
                except BaseException as error:
                    try:
                        send_json(control, {"type": "ABORT", "error": str(error)})
                    except OSError:
                        pass
                    raise
        finally:
            stop_all(processes)
    print(f"Demo passed. All 11 receivers have both files. Evidence: {evidence_path}")
    print(f"Original large MD5: {file_md5(root / 'peer2/shared' / files['large'].name)}")
    print(f"Peer13 large MD5:   {file_md5(root / 'peer13/shared' / files['large'].name)}")


def parser(config: dict) -> argparse.ArgumentParser:
    result = argparse.ArgumentParser(description=__doc__)
    commands = result.add_subparsers(dest="role", required=True)
    machine_a = commands.add_parser("machine-a", help="tracker only")
    machine_a.add_argument("--config", type=Path, default=DEFAULT_CONFIG)
    machine_a.add_argument("--host-ip", type=ipv4, required=True)
    machine_a.add_argument("--directory", type=Path, required=True)
    machine_a.add_argument("--control-port", type=port, default=config["control_port"])
    machine_a.add_argument("--tracker-port", type=port, default=config["tracker_port"])
    machine_a.add_argument("--peer-base", type=port, default=config["seed_peer_base"])
    machine_a.add_argument("--machine-b-peer-base", type=port,
                           default=config["machine_b_peer_base"])
    machine_a.add_argument("--update-interval", type=int,
                           default=config["update_interval_seconds"])
    machine_a.add_argument("--small-name", default=config["small_file_name"])
    machine_a.add_argument("--large-name", default=config["large_file_name"])
    machine_a.add_argument("--small-bytes", type=int, default=config["small_file_bytes"])
    machine_a.add_argument("--large-bytes", type=int, default=config["large_file_bytes"])
    machine_a.add_argument("--wave1-at", type=float, default=config["wave1_at_seconds"])
    machine_a.add_argument("--wave2-at", type=float, default=config["wave2_at_seconds"])
    machine_a.add_argument("--minimum-large-seconds", type=float,
                           default=config["minimum_large_seconds"])
    machine_a.add_argument("--wave2-delay-ms", type=int,
                           default=config["wave2_chunk_delay_ms"])
    machine_a.add_argument("--control-timeout", type=float,
                           default=config["control_timeout_seconds"])
    machine_a.add_argument("--skip-build", action="store_true")
    machine_a.add_argument("--prepare-only", action="store_true")
    machine_a.add_argument("--development-same-host", action="store_true",
                           help="local orchestration test only; never physical evidence")
    machine_a.set_defaults(run=run_machine_a)

    machine_b = commands.add_parser("machine-b", help="all thirteen peers")
    machine_b.add_argument("--config", type=Path, default=DEFAULT_CONFIG)
    machine_b.add_argument("--machine-a-ip", type=ipv4, required=True)
    machine_b.add_argument("--directory", type=Path, required=True)
    machine_b.add_argument("--control-port", type=port, default=config["control_port"])
    machine_b.add_argument("--connect-timeout", type=float,
                           default=config["connect_timeout_seconds"])
    machine_b.add_argument("--control-timeout", type=float,
                           default=config["control_timeout_seconds"])
    machine_b.add_argument("--skip-build", action="store_true")
    machine_b.add_argument("--prepare-only", action="store_true")
    machine_b.add_argument("--development-same-host", action="store_true",
                           help="local orchestration test only; never physical evidence")
    machine_b.set_defaults(run=run_machine_b)
    return result


def main() -> None:
    config_path = config_path_from_argv(sys.argv[1:])
    config = load_demo_config(config_path)
    args = parser(config).parse_args()
    args.config = config_path
    if args.role == "machine-a":
        if args.peer_base + 1 > 65535 or args.machine_b_peer_base + 10 > 65535:
            raise SystemExit("peer port range exceeds 65535")
        if not 0 < args.wave1_at < args.wave2_at:
            raise SystemExit("wave timings must satisfy 0 < wave1 < wave2")
        if args.small_bytes < 1 or args.large_bytes <= args.small_bytes:
            raise SystemExit("large fixture must be larger than the nonempty small fixture")
        if not 0 <= args.wave2_delay_ms <= 60000:
            raise SystemExit("wave2 delay must be 0..60000 milliseconds")
        if args.minimum_large_seconds < 0:
            raise SystemExit("minimum large-file duration cannot be negative")
    address = args.host_ip if args.role == "machine-a" else args.machine_a_ip
    if ipaddress.ip_address(address).is_loopback and not args.development_same_host:
        raise SystemExit("use the tracker Mac's LAN IPv4, not loopback")
    if args.role == "machine-a":
        overrides = {"control_port": args.control_port, "tracker_port": args.tracker_port,
                     "seed_peer_base": args.peer_base, "machine_b_peer_base": args.machine_b_peer_base,
                     "update_interval_seconds": args.update_interval, "small_file_name": args.small_name,
                     "large_file_name": args.large_name, "small_file_bytes": args.small_bytes,
                     "large_file_bytes": args.large_bytes, "wave1_at_seconds": args.wave1_at,
                     "wave2_at_seconds": args.wave2_at, "minimum_large_seconds": args.minimum_large_seconds,
                     "wave2_chunk_delay_ms": args.wave2_delay_ms}
        if any(config[key] != value for key, value in overrides.items()):
            raise SystemExit("put changed ports/timings/file sizes in a shared JSON and pass --config on both Macs")
    elif args.control_port != config["control_port"]:
        raise SystemExit("set control_port in the shared JSON on both Macs")
    args.run(args)


if __name__ == "__main__":
    main()
