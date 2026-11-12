#!/usr/bin/env python3
from __future__ import annotations

import hashlib
import pathlib
import platform
import socket
import subprocess
import sys
import tempfile
import threading
import time

from mock_tracker import MockTracker, MockTrackerState


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def read_line(sock: socket.socket) -> bytes:
    data = bytearray()
    while not data.endswith(b"\n"):
        part = sock.recv(1)
        if not part:
            break
        data.extend(part)
    return bytes(data)


def request_chunk(port: int, request: bytes) -> tuple[bytes, bytes]:
    with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
        sock.sendall(request)
        header = read_line(sock)
        if header == b"<GET invalid>\n":
            return header, b""
        assert header.startswith(b"<DATA ") and header.endswith(b">\n"), header
        length = int(header[6:-2])
        body = bytearray()
        while len(body) < length:
            part = sock.recv(length - len(body))
            assert part, "peer closed during chunk"
            body.extend(part)
        return header, bytes(body)


def wait_for_listener(port: int) -> None:
    deadline = time.time() + 8
    while time.time() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.05)
    raise AssertionError("upload listener did not start")


def run(binary: str) -> None:
    sample = bytes(range(256)) * 8
    sample_md5 = hashlib.md5(sample).hexdigest()
    track_body = (
        f"Filename: sample.bin\nFilesize: {len(sample)}\nDescription: integration_test\n"
        f"MD5: {sample_md5}\n# fixture\n127.0.0.1:40001:0:{len(sample)}:1\n"
    ).encode()
    state = MockTrackerState(sample_md5, track_body)
    tracker = MockTracker(("127.0.0.1", 0), state)
    tracker_port = int(tracker.server_address[1])
    tracker_thread = threading.Thread(target=tracker.serve_forever, daemon=True)
    tracker_thread.start()

    peer_port = free_port()
    with tempfile.TemporaryDirectory(prefix="person3_peer_") as temp_name:
        temp = pathlib.Path(temp_name)
        shared = temp / "shared"
        shared.mkdir()
        (shared / "sample.bin").write_bytes(sample)
        (temp / "clientThreadConfig.cfg").write_text(
            f"{tracker_port}\n127.0.0.1\n900\n", encoding="ascii"
        )
        (temp / "serverThreadConfig.cfg").write_text(
            f"{peer_port}\nshared\n", encoding="ascii"
        )
        process = subprocess.Popen(
            [binary, "--config-dir", str(temp)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        try:
            wait_for_listener(peer_port)

            # Legal boundary cases and concurrent binary-safe chunks.
            assert request_chunk(peer_port, b"<GET sample.bin 0 1>\n")[1] == sample[:1]
            assert request_chunk(peer_port, b"<GET sample.bin 0 1024>\n")[1] == sample[:1024]
            results: list[tuple[int, bytes]] = []

            def concurrent(start: int, end: int) -> None:
                results.append((start, request_chunk(
                    peer_port, f"<GET sample.bin {start} {end}>\n".encode()
                )[1]))

            workers = [
                threading.Thread(target=concurrent, args=(0, 512)),
                threading.Thread(target=concurrent, args=(512, 1024)),
                threading.Thread(target=concurrent, args=(1024, 1536)),
                threading.Thread(target=concurrent, args=(1536, 2048)),
            ]
            for worker in workers:
                worker.start()
            for worker in workers:
                worker.join()
            assert len(results) == 4
            for start, body in results:
                assert body == sample[start : start + 512]

            invalid_requests = [
                b"<GET sample.bin 0 1025>\n",
                b"<GET sample.bin 2040 2049>\n",
                b"<GET ../sample.bin 0 1>\n",
                b"<GET sample.bin 5 5>\n",
                b"not a request\n",
            ]
            for request in invalid_requests:
                assert request_chunk(peer_port, request)[0] == b"<GET invalid>\n"
            with socket.create_connection(("127.0.0.1", peer_port), timeout=5) as abrupt:
                abrupt.sendall(b"<GET sample.bin 0")

            commands = (
                f"createtracker sample.bin 2048 integration_test {sample_md5} "
                f"127.0.0.1 {peer_port}\n"
                f"updatetracker sample.bin 0 2048 127.0.0.1 {peer_port}\n"
                "REQ LIST\n"
                "GET sample.track\n"
                "GET corrupt.track\n"
                "quit\n"
            )
            output, _ = process.communicate(commands, timeout=15)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait(timeout=5)
            tracker.shutdown()
            tracker.server_close()
            tracker_thread.join(timeout=5)

        assert process.returncode == 0, output
        required_output = [
            "<createtracker succ>",
            "<updatetracker sample.bin succ>",
            "<REP LIST 1>",
            "cached verified tracker metadata:",
            "download complete:",
            "tracker metadata MD5 mismatch",
            "peer stopped cleanly",
        ]
        for expected in required_output:
            assert expected in output, f"missing {expected!r}\n--- output ---\n{output}"
        assert not (temp / "cache" / "sample.track").exists()
        assert (shared / "sample.bin").read_bytes() == sample
        assert not (temp / "cache" / "corrupt.track").exists()
        expected_requests = {
            "<REQ LIST>\n",
            "<GET sample.track>\n",
            "<GET corrupt.track>\n",
        }
        assert expected_requests.issubset(set(state.requests)), state.requests
        assert any(item.startswith("<createtracker sample.bin ") for item in state.requests)
        assert any(item.startswith("<updatetracker sample.bin ") for item in state.requests)

        print("PASS build/runtime: peer process started and stopped cleanly")
        print("PASS tracker commands: createtracker, updatetracker, REQ LIST, GET")
        print("PASS tracker cache: metadata verified; matching complete file cleans cache; tampered MD5 rejected")
        print("PASS upload concurrency: 4 simultaneous binary chunk requests")
        print("PASS upload boundaries: 1 and 1024 accepted; 1025 rejected")
        print("PASS upload validation: range, traversal, malformed, abrupt disconnect")
        print(f"NOTE environment: one {platform.system()} host using loopback mock tracker")
        print("--- peer observed output ---")
        print(output.rstrip())


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} /path/to/peer")
    run(sys.argv[1])
