#!/usr/bin/env python3
"""Exercise the tracker worker with the development handlers."""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


HOST = "127.0.0.1"
LIST = b"<REQ LIST>\n"
LIST_REPLY = b"DEV-STUB LIST\n"


def connect(port):
    return socket.create_connection((HOST, port), timeout=2)


def read_reply(peer):
    reply = bytearray()
    while part := peer.recv(4096):
        reply.extend(part)
    return bytes(reply)


def request(port, frame):
    with connect(port) as peer:
        peer.sendall(frame)
        peer.shutdown(socket.SHUT_WR)
        return read_reply(peer)


def wait_until_ready(server, port):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and server.poll() is None:
        try:
            with connect(port):
                return
        except ConnectionRefusedError:
            time.sleep(0.02)
    raise RuntimeError("tracker did not start")


def check_command_routes(port, commands):
    for frame, expected_reply in commands:
        assert request(port, frame) == expected_reply, frame
    print("PASS all four command routes")


def check_concurrent_requests(port, commands):
    requests = [frame for frame, _ in commands] * 10
    expected_replies = [reply for _, reply in commands] * 10

    # Other clients must get replies while this request is still incomplete.
    with connect(port) as slow_peer:
        slow_peer.sendall(b"<REQ ")
        with ThreadPoolExecutor(max_workers=16) as pool:
            replies = list(pool.map(lambda frame: request(port, frame), requests))
        assert replies == expected_replies

        # Leave the write side open to check that LF alone triggers the reply.
        slow_peer.sendall(b"LIST>\r\n")
        assert read_reply(slow_peer) == LIST_REPLY
    print("PASS 40 requests while a separate connection holds a split command open")


def check_invalid_requests(port):
    invalid_frames = (
        b"<UNKNOWN>\n",
        b"REQ LIST\n",
        b"<REQ LIST\n",
        b"<REQ LIST>>\n",
        b"<REQ LIST>\0\n",
        b"<REQ LIST>",
        b"<" + b"x" * 4096 + b">\n",
    )
    for frame in invalid_frames:
        assert request(port, frame) == b"<fail>\n", frame[:50]
    print("PASS malformed, unterminated, and oversized requests")


def check_disconnect_and_timeout(port):
    with connect(port) as disconnected:
        disconnected.sendall(b"<GET sample")
    with connect(port) as idle:
        idle.settimeout(8)
        assert idle.recv(1) == b""
    assert request(port, LIST) == LIST_REPLY
    print("PASS early disconnect, idle timeout, and subsequent request")


def test_connections(port):
    commands = (
        (LIST, LIST_REPLY),
        (b"<GET sample.bin.track >\n", b"DEV-STUB GET\n"),
        (
            b"<createtracker sample.bin 5 note "
            b"5d41402abc4b2a76b9719d911017c592 127.0.0.1 39001>\n",
            b"DEV-STUB createtracker\n",
        ),
        (b"<updatetracker sample.bin 0 5 127.0.0.1 39001>\n", b"DEV-STUB updatetracker\n"),
    )
    check_command_routes(port, commands)
    check_concurrent_requests(port, commands)
    check_invalid_requests(port)
    check_disconnect_and_timeout(port)


def main():
    executable = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        with socket.socket() as reserved:
            reserved.bind((HOST, 0))
            port = reserved.getsockname()[1]
        config = directory / "sconfig"
        # Exercise CRLF config files as well as a directory with a space.
        config.write_bytes(f"{port}\r\ntorrent files\r\n".encode("ascii"))
        with (directory / "tracker.log").open("w+") as log:
            server = subprocess.Popen(
                [executable, config],
                cwd=directory,
                stdout=log,
                stderr=subprocess.STDOUT,
            )
            try:
                wait_until_ready(server, port)
                assert (directory / "torrent files").is_dir()
                test_connections(port)
            except Exception:
                log.seek(0)
                print(log.read(), file=sys.stderr)
                raise
            finally:
                server.terminate()
                try:
                    server.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    server.kill()
                    server.wait()


if __name__ == "__main__":
    main()
