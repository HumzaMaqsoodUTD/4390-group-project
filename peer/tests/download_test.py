from __future__ import annotations

import hashlib
import pathlib
import platform
import re
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
from collections.abc import Callable
from contextlib import contextmanager


def read_line(sock: socket.socket) -> bytes:
    result = bytearray()
    while len(result) < 4096 and not result.endswith(b"\n"):
        part = sock.recv(1)
        if not part:
            break
        result.extend(part)
    return bytes(result)


class TrackerState:
    def __init__(self) -> None:
        self.body = b""
        self.body_factory: Callable[[int], bytes] | None = None
        self.get_count = 0
        self.requests: list[bytes] = []
        self.lock = threading.Lock()


class TrackerHandler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        request = read_line(self.request)
        if not request:
            return
        state = self.server.state
        with state.lock:
            state.requests.append(request)
            body = state.body
            if request.startswith(b"<GET "):
                state.get_count += 1
                if state.body_factory is not None:
                    body = state.body_factory(state.get_count)
        if request.startswith(b"<GET "):
            digest = hashlib.md5(body).hexdigest().encode()
            reply = b"<REP GET BEGIN>\n" + body + b"<REP GET END " + digest + b">\n"
        elif request.startswith(b"<updatetracker "):
            reply = b"<updatetracker sample.bin succ>\n"
        else:
            reply = b"<unknown fail>\n"
        try:
            self.request.sendall(reply)
        except OSError:
            pass


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True
    request_queue_size = 64


@contextmanager
def running_server(handler, state):
    server = Server(("127.0.0.1", 0), handler)
    server.state = state
    thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.02})
    thread.start()
    try:
        yield server
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)


class TransferStats:
    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.active = 0
        self.peak = 0


class SourceState:
    def __init__(self, data: bytes, start: int, end: int, mode: str = "good",
                 stats: TransferStats | None = None, gate: threading.Event | None = None,
                 delay: float = 0.03) -> None:
        self.data = data
        self.start = start
        self.end = end
        self.mode = mode
        self.stats = stats or TransferStats()
        self.gate = gate
        self.delay = delay
        self.requested = threading.Event()
        self.requests: list[tuple[int, int]] = []
        self.counts: dict[tuple[int, int], int] = {}
        self.lock = threading.Lock()


class SourceHandler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        state = self.server.state
        request = read_line(self.request)
        match = re.fullmatch(rb"<GET sample\.bin (\d+) (\d+)>\n", request)
        if match is None:
            return
        start, end = (int(value) for value in match.groups())
        with state.lock:
            state.requests.append((start, end))
            state.counts[(start, end)] = state.counts.get((start, end), 0) + 1
            count = state.counts[(start, end)]
        state.requested.set()
        with state.stats.lock:
            state.stats.active += 1
            state.stats.peak = max(state.stats.peak, state.stats.active)
        try:
            if not (state.start <= start < end <= state.end and end - start <= 1024):
                self.request.sendall(b"<GET invalid>\n")
                return
            if state.gate is not None:
                if not state.gate.wait(timeout=4):
                    return
            time.sleep(state.delay)
            body = state.data[start:end]
            if state.mode == "corrupt" and body:
                body = bytes([body[0] ^ 1]) + body[1:]
            header = f"<DATA {end - start}>\n".encode()
            if state.mode == "short" or (state.mode == "flaky" and count == 1):
                self.request.sendall(header + body[:1])
                return
            self.request.sendall(header[:3])
            self.request.sendall(header[3:] + body)
        except OSError:
            pass
        finally:
            with state.stats.lock:
                state.stats.active -= 1


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def configure(root: pathlib.Path, tracker_port: int, interval: int = 900) -> pathlib.Path:
    root.mkdir(parents=True, exist_ok=True)
    shared = root / "shared"
    shared.mkdir()
    (root / "clientThreadConfig.cfg").write_text(
        f"{tracker_port}\n127.0.0.1\n{interval}\n", encoding="ascii"
    )
    (root / "serverThreadConfig.cfg").write_text(
        f"{free_port()}\nshared\n", encoding="ascii"
    )
    return shared


def track(data: bytes, peers: list[tuple[int, int, int, int]],
          filename: str = "sample.bin") -> bytes:
    lines = [
        f"Filename: {filename}",
        f"Filesize: {len(data)}",
        "Description: download_test",
        f"MD5: {hashlib.md5(data).hexdigest()}",
    ]
    lines.extend(f"127.0.0.1:{port}:{start}:{end}:{stamp}"
                 for port, start, end, stamp in peers)
    return ("\n".join(lines) + "\n").encode()


def execute(binary: str, root: pathlib.Path, commands: str, timeout: int = 20):
    return subprocess.run([binary, "--config-dir", str(root)], input=commands,
                          text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          timeout=timeout, check=True).stdout


def assert_clean(shared: pathlib.Path, recoverable: bool = False) -> None:
    staging = shared / ".downloads"
    allowed = {".lock", ".state", ".part"} if recoverable else {".lock"}
    assert not staging.exists() or all(path.suffix in allowed for path in staging.iterdir())


def updates(state: TrackerState) -> list[bytes]:
    with state.lock:
        return [request for request in state.requests if request.startswith(b"<updatetracker ")]


def wait_for_listener(port: int) -> None:
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.03)
    raise AssertionError("seed peer did not start")


def test_real_peer(binary: str, root: pathlib.Path) -> None:
    data = bytes(range(256)) * 17 + b"\x00\xfflast"
    state = TrackerState()
    with running_server(TrackerHandler, state) as tracker:
        seed_dir = root / "seed"
        seed_shared = configure(seed_dir, tracker.server_address[1])
        (seed_shared / "sample.bin").write_bytes(data)
        peer_port = int((seed_dir / "serverThreadConfig.cfg").read_text().splitlines()[0])
        state.body = track(data, [(peer_port, 0, len(data), int(time.time()))])
        seed = subprocess.Popen([binary, "--config-dir", str(seed_dir)],
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True)
        try:
            wait_for_listener(peer_port)
            download_dir = root / "single"
            shared = configure(download_dir, tracker.server_address[1])
            output = execute(binary, download_dir, "GET sample.bin.track\nquit\n")
            assert "download complete:" in output, output
            assert (shared / "sample.bin").read_bytes() == data
            assert state.get_count == 1, state.requests
            assert not (download_dir / "cache" / "sample.bin.track").exists()
            assert len(updates(state)) == 1, state.requests
            assert_clean(shared)
            output = execute(binary, download_dir, "GET sample.bin.track\nquit\n")
            assert "download complete:" in output, output
            assert (shared / "sample.bin").read_bytes() == data
            assert not (download_dir / "cache" / "sample.bin.track").exists()
            (shared / "sample.bin").write_bytes(b"keep existing different data")
            output = execute(binary, download_dir, "GET sample.bin.track\nquit\n")
            assert "destination already exists" in output, output
            assert (shared / "sample.bin").read_bytes() == b"keep existing different data"
            assert (download_dir / "cache" / "sample.bin.track").exists()
        finally:
            seed_output, _ = seed.communicate("quit\n", timeout=15)
        assert seed.returncode == 0, seed_output
        assert "upload served" in seed_output, seed_output
    print("PASS GET starts a single-source download once, removes its cache, and protects existing files")


def test_parallel_and_fallback(binary: str, root: pathlib.Path) -> None:
    data = bytes(range(256)) * 33 + b"end"
    split = 777
    stats = TransferStats()
    bad = SourceState(data, 0, len(data), "short", stats)
    stale = SourceState(data, 0, len(data), stats=stats)
    first = SourceState(data, 0, split, stats=stats)
    second = SourceState(data, split, len(data), stats=stats)
    state = TrackerState()
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, bad) as bad_server, \
         running_server(SourceHandler, stale) as stale_server, \
         running_server(SourceHandler, first) as first_server, \
         running_server(SourceHandler, second) as second_server:
        now = int(time.time())
        state.body = track(data, [
            (bad_server.server_address[1], 0, len(data), now),
            (stale_server.server_address[1], 0, len(data), now - 4000),
            (first_server.server_address[1], 0, split, now - 1),
            (second_server.server_address[1], split, len(data), now - 1),
        ])
        download_dir = root / "parallel"
        shared = configure(download_dir, tracker.server_address[1])
        output = execute(binary, download_dir, "download sample.bin.track\nquit\n")
        assert "download complete:" in output, output
        assert (shared / "sample.bin").read_bytes() == data
        assert bad.requests and first.requests and second.requests
        assert not stale.requests
        assert stats.peak > 1, stats.peak
        assert all(0 < end - start <= 1024
                   for source in (bad, first, second) for start, end in source.requests)
        assert all(end <= split for start, end in first.requests)
        assert all(start >= split for start, end in second.requests)
        assert len(updates(state)) == 1
        assert_clean(shared)
    print("PASS concurrent partial-range sources, failed-peer fallback, and stale-peer exclusion")


def test_newest_peer_first(binary: str, root: pathlib.Path) -> None:
    data = bytes(range(256)) * 12
    state = TrackerState()
    older = SourceState(data, 0, len(data))
    newest = SourceState(data, 0, len(data))
    broken = SourceState(data, 0, len(data), "short")
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, older) as older_server, \
         running_server(SourceHandler, newest) as newest_server, \
         running_server(SourceHandler, broken) as broken_server:
        now = int(time.time())
        state.body = track(data, [
            (older_server.server_address[1], 0, len(data), now - 30),
            (newest_server.server_address[1], 0, len(data), now),
        ])
        first_dir = root / "newest"
        shared = configure(first_dir, tracker.server_address[1])
        output = execute(binary, first_dir, "GET sample.bin.track\nquit\n")
        assert "download complete:" in output, output
        assert (shared / "sample.bin").read_bytes() == data
        assert newest.requests and not older.requests

        state.body = track(data, [
            (older_server.server_address[1], 0, len(data), now - 30),
            (broken_server.server_address[1], 0, len(data), now),
        ])
        fallback_dir = root / "newest_fallback"
        fallback_shared = configure(fallback_dir, tracker.server_address[1])
        output = execute(binary, fallback_dir, "GET sample.bin.track\nquit\n")
        assert "download complete:" in output, output
        assert (fallback_shared / "sample.bin").read_bytes() == data
        assert broken.requests and older.requests
        assert set(older.requests).issubset(set(broken.requests))
    print("PASS newest eligible peer is tried first, with older-peer fallback")


def test_refresh_after_failure(binary: str, root: pathlib.Path) -> None:
    data = bytes(range(256)) * 9
    state = TrackerState()
    bad = SourceState(data, 0, len(data), "short")
    good = SourceState(data, 0, len(data))
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, bad) as bad_server, \
         running_server(SourceHandler, good) as good_server:
        def changing_peers(count: int) -> bytes:
            port = bad_server.server_address[1] if count == 1 else good_server.server_address[1]
            return track(data, [(port, 0, len(data), int(time.time()))])

        state.body_factory = changing_peers
        download_dir = root / "refresh_failure"
        shared = configure(download_dir, tracker.server_address[1])
        output = execute(binary, download_dir, "GET sample.bin.track\nquit\n")
        assert "download complete:" in output, output
        assert "refreshing tracker metadata" in output, output
        assert (shared / "sample.bin").read_bytes() == data
        assert state.get_count == 2, state.requests
        assert bad.requests and good.requests
        assert not (download_dir / "cache" / "sample.bin.track").exists()

        state.get_count = 0
        altered = b"z" * len(data)

        def changing_identity(count: int) -> bytes:
            body = data if count == 1 else altered
            return track(body, [(bad_server.server_address[1], 0, len(body), int(time.time()))])

        state.body_factory = changing_identity
        changed_dir = root / "refresh_changed_identity"
        changed_shared = configure(changed_dir, tracker.server_address[1])
        output = execute(binary, changed_dir, "GET sample.bin.track\nquit\n")
        assert "tracker file identity changed during download" in output, output
        assert not (changed_shared / "sample.bin").exists()
        cached = (changed_dir / "cache" / "sample.bin.track").read_bytes()
        assert hashlib.md5(data).hexdigest().encode() in cached
        assert hashlib.md5(altered).hexdigest().encode() not in cached
        assert not list((changed_dir / "cache").glob(".refresh-*"))
        assert_clean(changed_shared, recoverable=True)
    print("PASS failed peers trigger verified metadata refresh; changed file identity is rejected")


def test_refresh_during_transfer(binary: str, root: pathlib.Path) -> None:
    data = bytes(range(256)) * 600
    state = TrackerState()
    source = SourceState(data, 0, len(data), delay=0.25)
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, source) as server:
        state.body_factory = lambda count: track(
            data, [(server.server_address[1], 0, len(data), int(time.time()))]
        )
        download_dir = root / "refresh_long"
        shared = configure(download_dir, tracker.server_address[1], interval=1)
        output = execute(binary, download_dir, "GET sample.bin.track\nquit\n", timeout=30)
        assert "download complete:" in output, output
        assert "refreshing tracker metadata" in output, output
        assert state.get_count >= 2, state.requests
        assert (shared / "sample.bin").read_bytes() == data
        assert len(source.requests) == len(set(source.requests))
        assert not (download_dir / "cache" / "sample.bin.track").exists()
        assert_clean(shared)
    print("PASS long transfer refreshes expired peers without re-downloading completed ranges")


def test_retries_and_checksum(binary: str, root: pathlib.Path) -> None:
    data = bytes(range(256)) * 10 + b"tail"
    state = TrackerState()
    flaky = SourceState(data, 0, len(data), "flaky")
    corrupt = SourceState(data, 0, len(data), "corrupt")
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, flaky) as flaky_server, \
         running_server(SourceHandler, corrupt) as corrupt_server:
        now = int(time.time())
        state.body = track(data, [(flaky_server.server_address[1], 0, len(data), now)])
        retry_dir = root / "retry"
        shared = configure(retry_dir, tracker.server_address[1])
        output = execute(binary, retry_dir, "download sample.bin.track\nquit\n")
        assert "download complete:" in output, output
        assert (shared / "sample.bin").read_bytes() == data
        assert flaky.counts and all(count >= 2 for count in flaky.counts.values())
        state.requests.clear()
        state.body = track(data, [(corrupt_server.server_address[1], 0, len(data), now)])
        corrupt_dir = root / "corrupt"
        corrupt_shared = configure(corrupt_dir, tracker.server_address[1])
        output = execute(binary, corrupt_dir, "download sample.bin.track\nquit\n")
        assert "size or MD5 does not match" in output, output
        assert not (corrupt_shared / "sample.bin").exists()
        assert (corrupt_dir / "cache" / "sample.bin.track").exists()
        assert not updates(state)
        assert_clean(corrupt_shared)
    print("PASS transient failures retry; corrupted files are not published or advertised")


def test_missing_ranges_and_metadata(binary: str, root: pathlib.Path) -> None:
    data = b"x" * 5000
    state = TrackerState()
    source = SourceState(data, 0, len(data))
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, source) as server:
        port = server.server_address[1]
        now = int(time.time())
        cases = [
            ("stale", track(data, [(port, 0, len(data), now - 4000)]), "no fresh peer"),
            ("gap", track(data, [(port, 0, 1000, now), (port, 2000, len(data), now)]),
             "no fresh peer covers byte 1000"),
            ("unsafe", track(data, [(port, 0, len(data), now)], "../sample.bin"),
             "invalid tracker filename"),
            ("empty_range_nonempty", track(data, [(port, 1, 1, now)]), "invalid empty peer range"),
            ("empty_out_of_bounds", track(b"", [(port, 0, 1, now)]), "range exceeds file size"),
        ]
        for name, body, expected in cases:
            state.body = body
            state.requests.clear()
            download_dir = root / name
            shared = configure(download_dir, tracker.server_address[1])
            output = execute(binary, download_dir, "download sample.bin.track\nquit\n")
            assert expected in output, output
            assert not (shared / "sample.bin").exists()
            assert (download_dir / "cache" / "sample.bin.track").exists()
            assert not updates(state)
            assert_clean(shared, recoverable=True)
        for label, peers in [("empty", []), ("empty_with_seed", [(port, 0, 0, now)])]:
            state.body = track(b"", peers)
            state.requests.clear()
            empty_dir = root / label
            shared = configure(empty_dir, tracker.server_address[1])
            source.requests.clear()
            output = execute(binary, empty_dir, "download sample.bin.track\nquit\n")
            assert "download complete:" in output, output
            assert (shared / "sample.bin").read_bytes() == b""
            assert not (empty_dir / "cache" / "sample.bin.track").exists()
            assert len(updates(state)) == 1 and b" 0 0 " in updates(state)[0]
            assert not source.requests
            assert_clean(shared)
    print("PASS missing ranges, expired peers, unsafe metadata, and empty files")


def test_no_partial_advertisement(binary: str, root: pathlib.Path) -> None:
    data = bytes(range(256)) * 16
    gate = threading.Event()
    source = SourceState(data, 0, len(data), gate=gate)
    state = TrackerState()
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, source) as server:
        state.body = track(data, [(server.server_address[1], 0, len(data), int(time.time()))])
        download_dir = root / "staged"
        shared = configure(download_dir, tracker.server_address[1], interval=1)
        process = subprocess.Popen([binary, "--config-dir", str(download_dir)],
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True)
        try:
            process.stdin.write("download sample.bin.track\nquit\n")
            process.stdin.flush()
            assert source.requested.wait(timeout=5)
            time.sleep(2.2)
            assert not (shared / "sample.bin").exists()
            assert not updates(state), state.requests
            gate.set()
            output, _ = process.communicate(timeout=15)
            assert process.returncode == 0 and "download complete:" in output, output
            assert (shared / "sample.bin").read_bytes() == data
            assert len(updates(state)) == 1, state.requests
            assert_clean(shared)
        finally:
            gate.set()
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
    print("PASS incomplete downloads remain hidden during periodic tracker updates")


def test_segment_callback(harness: str, root: pathlib.Path) -> None:
    data = bytes(range(256)) * 13 + b"tail"
    source = SourceState(data, 0, len(data))
    state = TrackerState()
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, source) as server:
        state.body = track(data, [(server.server_address[1], 0, len(data), int(time.time()))])
        callback_dir = root / "callback"
        shared = configure(callback_dir, tracker.server_address[1])
        result = subprocess.run([harness, str(callback_dir), "accept"], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15)
        assert result.returncode == 0, result.stdout
        segments = sorted((int(start), int(end), int(first)) for start, end, first in
                          re.findall(r"SEGMENT (\d+) (\d+) (\d+)", result.stdout))
        cursor = 0
        for start, end, first in segments:
            assert start == cursor and start < end <= len(data)
            assert first == data[start]
            cursor = end
        assert cursor == len(data)
        assert (shared / "sample.bin").read_bytes() == data
        reject_dir = root / "callback_reject"
        rejected_shared = configure(reject_dir, tracker.server_address[1])
        result = subprocess.run([harness, str(reject_dir), "reject"], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15)
        assert result.returncode == 1 and "segment completion callback failed" in result.stdout
        assert not (rejected_shared / "sample.bin").exists()
        assert (reject_dir / "cache" / "sample.bin.track").exists()
        assert_clean(rejected_shared, recoverable=True)
    print("PASS segment callback receives readable, nonoverlapping ranges and can stop a download")


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} /path/to/peer /path/to/callback-test")
    binary = str(pathlib.Path(sys.argv[1]).resolve())
    harness = str(pathlib.Path(sys.argv[2]).resolve())
    with tempfile.TemporaryDirectory(prefix="peer_download_") as name:
        root = pathlib.Path(name)
        test_real_peer(binary, root)
        test_parallel_and_fallback(binary, root)
        test_newest_peer_first(binary, root)
        test_refresh_after_failure(binary, root)
        test_refresh_during_transfer(binary, root)
        test_retries_and_checksum(binary, root)
        test_missing_ranges_and_metadata(binary, root)
        test_no_partial_advertisement(binary, root)
        test_segment_callback(harness, root)
    print(f"NOTE environment: one {platform.system()} host using a mock tracker")


if __name__ == "__main__":
    main()
