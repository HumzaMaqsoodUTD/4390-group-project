#!/usr/bin/env python3
"""Threaded local tracker fixture for Person 3 integration tests only."""

from __future__ import annotations

import hashlib
import socketserver
import threading


class MockTrackerState:
    def __init__(self, shared_md5: str, track_body: bytes) -> None:
        self.shared_md5 = shared_md5
        self.track_body = track_body
        self.requests: list[str] = []
        self.lock = threading.Lock()

    def record(self, request: str) -> None:
        with self.lock:
            self.requests.append(request)


class MockTrackerHandler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        chunks = bytearray()
        while b"\n" not in chunks and len(chunks) < 4096:
            part = self.request.recv(1024)
            if not part:
                break
            chunks.extend(part)
        request = bytes(chunks).decode("ascii", errors="replace")
        state: MockTrackerState = self.server.state  # type: ignore[attr-defined]
        state.record(request)

        if request.startswith("<createtracker "):
            response = b"<createtracker succ>\n"
        elif request.startswith("<updatetracker "):
            fields = request.strip()[1:-1].split()
            filename = fields[1] if len(fields) > 1 else "unknown"
            response = f"<updatetracker {filename} succ>\n".encode()
        elif request == "<REQ LIST>\n":
            response = (
                f"<REP LIST 1>\n<1 sample.bin 2048 {state.shared_md5}>\n"
                "<REP LIST END>\n"
            ).encode()
        elif request == "<GET sample.track>\n":
            digest = hashlib.md5(state.track_body).hexdigest()
            response = b"<REP GET BEGIN>\n" + state.track_body + f"<REP GET END {digest}>\n".encode()
        elif request == "<GET corrupt.track>\n":
            response = (
                b"<REP GET BEGIN>\n" + state.track_body
                + b"<REP GET END 00000000000000000000000000000000>\n"
            )
        else:
            response = b"<unknown fail>\n"
        self.request.sendall(response)


class MockTracker(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, address: tuple[str, int], state: MockTrackerState) -> None:
        super().__init__(address, MockTrackerHandler)
        self.state = state

