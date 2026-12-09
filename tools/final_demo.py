#!/usr/bin/env python3
"""Synchronized two-machine, thirteen-peer CS 4390 final demonstration.

Machine A owns the tracker plus Peer1/Peer2 seeds. Machine B owns Peer3-Peer13.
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
from pathlib import Path
import platform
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
        "control_port", "tracker_port", "machine_a_peer_base",
        "machine_b_peer_base", "update_interval_seconds", "small_file_name",
        "large_file_name", "small_file_bytes", "large_file_bytes",
        "wave1_at_seconds", "wave2_at_seconds", "minimum_large_seconds",
        "wave2_chunk_delay_ms", "connect_timeout_seconds",
        "control_timeout_seconds",
    }
    if not isinstance(values, dict):
        raise SystemExit(f"demo config must contain one JSON object: {path}")
    missing = required - values.keys()
    if missing:
        raise SystemExit(f"demo config missing fields: {', '.join(sorted(missing))}")
    for field in ("control_port", "tracker_port", "machine_a_peer_base",
                  "machine_b_peer_base"):
        try:
            values[field] = port(str(values[field]))
        except (ValueError, argparse.ArgumentTypeError) as error:
            raise SystemExit(f"invalid {field} in {path}: {error}") from error
    for field in ("update_interval_seconds", "small_file_bytes", "large_file_bytes",
                  "wave2_chunk_delay_ms"):
        if not isinstance(values[field], int):
            raise SystemExit(f"{field} in {path} must be an integer")
    for field in ("wave1_at_seconds", "wave2_at_seconds", "minimum_large_seconds",
                  "connect_timeout_seconds", "control_timeout_seconds"):
        if not isinstance(values[field], (int, float)):
            raise SystemExit(f"{field} in {path} must be numeric")
    for field in ("small_file_name", "large_file_name"):
        name = values[field]
        if (not isinstance(name, str) or not name or Path(name).name != name or
                name in {".", ".."}):
            raise SystemExit(f"{field} in {path} must be a plain filename")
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
    if address.is_loopback or address.is_unspecified or address.is_multicast:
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
            print(rendered, flush=True)
            with self.condition:
                self.lines.append((seen, text))
                self.condition.notify_all()
        with self.condition:
            self.condition.notify_all()

    def send(self, *commands: str) -> None:
        if self.process.stdin is None:
            raise RuntimeError(f"{self.label} has no command input")
        for command in commands:
            print(f"[{self.timeline.stamp()}] [{self.label}] COMMAND {command}", flush=True)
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


def run_machine_a(args: argparse.Namespace) -> None:
    with socket.socket() as ownership:
        ownership.bind((args.host_ip, 0))
    root = new_directory(args.directory)
    evidence_path = root / "machine-a-evidence.json"
    evidence = {
        "status": "failed", "role": "machine-a", "started_utc": utc_now(),
        "machine_id": machine_id(), "hostname": platform.node(),
        "platform": platform.platform(), "host_ip": args.host_ip,
        "physical_two_machine": not args.development_same_host,
    }
    atomic_json(evidence_path, evidence)
    if not args.skip_build:
        build()
    tracker_root = root / "tracker"
    tracker_root.mkdir()
    torrents = tracker_root / "torrents"
    torrents.mkdir()
    (tracker_root / "sconfig").write_text(f"{args.tracker_port}\n{torrents}\n")
    peer1_root = write_peer_config(root / "peer1", args.host_ip, args.tracker_port,
                                   args.peer_base, args.update_interval, 0)
    peer2_root = write_peer_config(root / "peer2", args.host_ip, args.tracker_port,
                                   args.peer_base + 1, args.update_interval, 0)
    small_path = peer1_root / "shared" / args.small_name
    large_path = peer2_root / "shared" / args.large_name
    write_fixture(small_path, args.small_bytes, b"CS4390-small-file")
    write_fixture(large_path, args.large_bytes, b"CS4390-large-file")
    files = {
        "small": DemoFile(args.small_name, args.small_bytes, file_md5(small_path)),
        "large": DemoFile(args.large_name, args.large_bytes, file_md5(large_path)),
    }
    timeline = Timeline()
    processes: list[ManagedProcess] = []
    seeds: list[ManagedProcess] = []
    with FailureEvidence(evidence_path, evidence), socket.socket() as listener:
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind((args.host_ip, args.control_port))
        listener.listen(1)
        print(
            "\nMachine A is prepared. On Machine B run:\n"
            f"python3 tools/final_demo.py machine-b --machine-a-ip {args.host_ip} "
            f"--directory /tmp/cs4390-final-b\n\n"
            f"Waiting on control port {args.host_ip}:{args.control_port} ...",
            flush=True,
        )
        connection, address = listener.accept()
        with connection:
            connection.settimeout(args.control_timeout)
            control = connection.makefile("rw", buffering=1)
            hello = receive_json(control)
            same_machine = hello.get("machine_id") == evidence["machine_id"]
            if (hello.get("type") != "HELLO" or
                    (same_machine and not (args.development_same_host and
                                           hello.get("development_same_host")))):
                raise RuntimeError("Machine B must be a distinct physical computer")
            evidence["machine_b"] = hello
            timeline.begin()
            tracker = ManagedProcess(
                "Tracker", [str(REPO / "tracker" / "tracker"), str(tracker_root / "sconfig")],
                root / "tracker.log", timeline, stdin=False,
            )
            processes.append(tracker)
            try:
                wait_port("127.0.0.1", args.tracker_port)
                for number, peer_root in ((1, peer1_root), (2, peer2_root)):
                    peer = ManagedProcess(
                        f"Peer{number}",
                        [str(REPO / "peer" / "peer"), "--config-dir", str(peer_root)],
                        root / f"peer{number}.log", timeline,
                    )
                    processes.append(peer)
                    seeds.append(peer)
                    wait_port("127.0.0.1", args.peer_base + number - 1)
                small = files["small"]
                large = files["large"]
                seeds[0].send(
                    f"createtracker {small.name} {small.size} small_demo {small.md5} "
                    f"{args.host_ip} {args.peer_base}",
                    f"updatetracker {small.name} 0 {small.size} {args.host_ip} {args.peer_base}",
                )
                seeds[1].send(
                    f"createtracker {large.name} {large.size} large_demo {large.md5} "
                    f"{args.host_ip} {args.peer_base + 1}",
                    f"updatetracker {large.name} 0 {large.size} {args.host_ip} {args.peer_base + 1}",
                )
                seeds[0].wait_for("<createtracker succ>")
                seeds[0].wait_for(f"<updatetracker {small.name} succ>")
                seeds[1].wait_for("<createtracker succ>")
                seeds[1].wait_for(f"<updatetracker {large.name} succ>")
                seeds[0].send("REQ LIST")
                seeds[0].wait_for("<REP LIST 2>")
                session = {
                    "type": "START", "machine_id": evidence["machine_id"],
                    "host_ip": args.host_ip, "tracker_port": args.tracker_port,
                    "peer_base": args.machine_b_peer_base,
                    "update_interval": args.update_interval,
                    "wave1_at": args.wave1_at, "wave2_at": args.wave2_at,
                    "elapsed_at_start": timeline.elapsed(),
                    "minimum_large_seconds": args.minimum_large_seconds,
                    "wave2_delay_ms": args.wave2_delay_ms,
                    "files": {key: value.__dict__ for key, value in files.items()},
                }
                send_json(control, session)
                evidence.update(session=session, status="running")
                atomic_json(evidence_path, evidence)
                seeds_stopped = False
                while True:
                    message = receive_json(control)
                    if message.get("type") == "STOP_SEEDS":
                        stopped_at = timeline.elapsed()
                        for seed in seeds:
                            seed.stop()
                        seeds.clear()
                        seeds_stopped = True
                        evidence["seeds_stopped_at_seconds"] = stopped_at
                        print(f"[{timeline.stamp()}] Peer1 terminated", flush=True)
                        print(f"[{timeline.stamp()}] Peer2 terminated", flush=True)
                        send_json(control, {"type": "SEEDS_STOPPED", "at": stopped_at})
                    elif message.get("type") == "COMPLETE":
                        evidence["machine_b_result"] = message
                        evidence["status"] = "passed" if seeds_stopped and message.get("status") == "passed" else "failed"
                        evidence["completed_utc"] = utc_now()
                        atomic_json(evidence_path, evidence)
                        send_json(control, {"type": "ACK", "status": evidence["status"]})
                        break
                    elif message.get("type") == "ABORT":
                        raise RuntimeError(str(message.get("error", "Machine B aborted")))
            finally:
                stop_all(processes)
    if evidence["status"] != "passed":
        raise RuntimeError(f"final demo failed; see {evidence_path}")
    print(f"Final demo passed on Machine A. Evidence: {evidence_path}")


def verify_receiver_files(peer_root: Path, files: dict[str, DemoFile]) -> dict:
    verified = {}
    for key, expected in files.items():
        path = peer_root / "shared" / expected.name
        if not path.is_file():
            raise RuntimeError(f"missing completed file: {path}")
        actual = {"size": path.stat().st_size, "md5": file_md5(path)}
        if actual != {"size": expected.size, "md5": expected.md5}:
            raise RuntimeError(f"integrity failure for {path}: {actual}")
        verified[key] = actual
    return verified


def run_machine_b(args: argparse.Namespace) -> None:
    root = new_directory(args.directory)
    evidence_path = root / "machine-b-evidence.json"
    evidence = {
        "status": "failed", "role": "machine-b", "started_utc": utc_now(),
        "machine_id": machine_id(), "hostname": platform.node(),
        "platform": platform.platform(), "machine_a_ip": args.machine_a_ip,
        "physical_two_machine": not args.development_same_host,
    }
    atomic_json(evidence_path, evidence)
    if not args.skip_build:
        build()
    local_ip = routed_ip(args.machine_a_ip, args.control_port)
    if local_ip == args.machine_a_ip or ipaddress.ip_address(local_ip).is_loopback:
        raise RuntimeError("Machine A and Machine B must use distinct non-loopback addresses")
    evidence["local_ip"] = local_ip
    connection = connect_with_retry(args.machine_a_ip, args.control_port, args.connect_timeout)
    timeline = Timeline()
    processes: list[ManagedProcess] = []
    receivers: dict[int, tuple[ManagedProcess, Path, float]] = {}
    try:
        with connection:
            connection.settimeout(args.control_timeout)
            control = connection.makefile("rw", buffering=1)
            send_json(control, {
                "type": "HELLO", "machine_id": evidence["machine_id"],
                "hostname": evidence["hostname"], "platform": evidence["platform"],
                "ipv4": local_ip,
                "development_same_host": args.development_same_host,
            })
            session = receive_json(control)
            if (session.get("type") != "START" or
                    (session.get("machine_id") == evidence["machine_id"] and
                     not args.development_same_host)):
                raise RuntimeError("invalid Machine A session")
            timeline.begin(float(session.get("elapsed_at_start", 0.0)))
            files = {key: DemoFile(**value) for key, value in session["files"].items()}
            evidence["session"] = session
            atomic_json(evidence_path, evidence)

            def start_peer(number: int, delay_ms: int) -> None:
                peer_root = write_peer_config(
                    root / f"peer{number}", args.machine_a_ip, int(session["tracker_port"]),
                    int(session["peer_base"]) + number - 3,
                    int(session["update_interval"]), delay_ms,
                )
                peer = ManagedProcess(
                    f"Peer{number}",
                    [str(REPO / "peer" / "peer"), "--config-dir", str(peer_root)],
                    root / f"peer{number}.log", timeline,
                )
                processes.append(peer)
                wait_port("127.0.0.1", int(session["peer_base"]) + number - 3)
                peer.send(
                    "REQ LIST",
                    f"GET {files['small'].name}.track",
                    f"GET {files['large'].name}.track",
                )
                large_started = peer.wait_for(
                    "download started:", files["large"].name, timeout=15
                )
                receivers[number] = (peer, peer_root, large_started)

            timeline.sleep_until(float(session["wave1_at"]))
            print(f"[{timeline.stamp()}] Starting Peers 3-8", flush=True)
            for number in range(3, 9):
                start_peer(number, 0)

            timeline.sleep_until(float(session["wave2_at"]))
            wave1_verified = {}
            for number in range(3, 9):
                peer, peer_root, _ = receivers[number]
                peer.wait_for("download complete:", files["large"].name, timeout=5)
                wave1_verified[f"peer{number}"] = verify_receiver_files(peer_root, files)
            print(f"[{timeline.stamp()}] Starting Peers 9-13", flush=True)
            for number in range(9, 14):
                start_peer(number, int(session["wave2_delay_ms"]))
            send_json(control, {"type": "STOP_SEEDS"})
            stopped = receive_json(control)
            if stopped.get("type") != "SEEDS_STOPPED":
                raise RuntimeError("Machine A did not confirm seed termination")

            wave2_verified = {}
            durations = {}
            deadline = float(session["minimum_large_seconds"]) + 120.0
            for number in range(9, 14):
                peer, peer_root, large_started = receivers[number]
                completed_at = peer.wait_for(
                    "download complete:", files["large"].name, timeout=deadline
                )
                duration = completed_at - large_started
                if duration < float(session["minimum_large_seconds"]):
                    raise RuntimeError(
                        f"Peer{number} large download was only {duration:.2f}s; "
                        f"minimum is {session['minimum_large_seconds']}s"
                    )
                durations[f"peer{number}"] = duration
                wave2_verified[f"peer{number}"] = verify_receiver_files(peer_root, files)
            evidence.update(
                status="awaiting-machine-a-ack",
                wave1_verified=wave1_verified, wave2_verified=wave2_verified,
                large_download_seconds=durations,
                seed_stop_confirmation=stopped,
            )
            atomic_json(evidence_path, evidence)
            send_json(control, {
                "type": "COMPLETE", "status": "passed",
                "machine_b_evidence": str(evidence_path),
                "minimum_large_seconds": min(durations.values()),
            })
            acknowledgement = receive_json(control)
            if acknowledgement.get("status") != "passed":
                raise RuntimeError("Machine A did not accept the completed demonstration")
            evidence.update(status="passed", completed_utc=utc_now())
            atomic_json(evidence_path, evidence)
    except Exception as error:
        evidence["status"] = "failed"
        evidence["error"] = str(error)
        evidence["completed_utc"] = utc_now()
        atomic_json(evidence_path, evidence)
        try:
            if connection.fileno() >= 0:
                control = connection.makefile("w", buffering=1)
                send_json(control, {"type": "ABORT", "error": str(error)})
        except Exception:
            pass
        raise
    finally:
        stop_all(processes)
    print(f"Final demo passed on Machine B. Evidence: {evidence_path}")


def parser(config: dict) -> argparse.ArgumentParser:
    result = argparse.ArgumentParser(description=__doc__)
    commands = result.add_subparsers(dest="role", required=True)
    machine_a = commands.add_parser("machine-a", help="tracker plus Peer1/Peer2")
    machine_a.add_argument("--config", type=Path, default=DEFAULT_CONFIG)
    machine_a.add_argument("--host-ip", type=ipv4, required=True)
    machine_a.add_argument("--directory", type=Path, required=True)
    machine_a.add_argument("--control-port", type=port, default=config["control_port"])
    machine_a.add_argument("--tracker-port", type=port, default=config["tracker_port"])
    machine_a.add_argument("--peer-base", type=port, default=config["machine_a_peer_base"])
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
    machine_a.add_argument("--development-same-host", action="store_true",
                           help="local orchestration test only; never physical evidence")
    machine_a.set_defaults(run=run_machine_a)

    machine_b = commands.add_parser("machine-b", help="Peer3-Peer13")
    machine_b.add_argument("--config", type=Path, default=DEFAULT_CONFIG)
    machine_b.add_argument("--machine-a-ip", type=ipv4, required=True)
    machine_b.add_argument("--directory", type=Path, required=True)
    machine_b.add_argument("--control-port", type=port, default=config["control_port"])
    machine_b.add_argument("--connect-timeout", type=float,
                           default=config["connect_timeout_seconds"])
    machine_b.add_argument("--control-timeout", type=float,
                           default=config["control_timeout_seconds"])
    machine_b.add_argument("--skip-build", action="store_true")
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
    args.run(args)


if __name__ == "__main__":
    main()
