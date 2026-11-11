#!/usr/bin/env python3
"""Request one binary-safe chunk from a running peer."""

from __future__ import annotations

import argparse
import socket


def receive_line(sock: socket.socket) -> bytes:
    data = bytearray()
    while not data.endswith(b"\n"):
        part = sock.recv(1)
        if not part:
            raise RuntimeError("peer closed before response header")
        data.extend(part)
    return bytes(data)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("host")
    parser.add_argument("port", type=int)
    parser.add_argument("filename")
    parser.add_argument("start", type=int)
    parser.add_argument("end", type=int)
    parser.add_argument("--output")
    args = parser.parse_args()

    with socket.create_connection((args.host, args.port), timeout=5) as sock:
        sock.sendall(f"<GET {args.filename} {args.start} {args.end}>\n".encode())
        header = receive_line(sock)
        if header == b"<GET invalid>\n":
            raise SystemExit("peer rejected request")
        if not header.startswith(b"<DATA ") or not header.endswith(b">\n"):
            raise SystemExit(f"unexpected response: {header!r}")
        expected = int(header[6:-2])
        body = bytearray()
        while len(body) < expected:
            part = sock.recv(expected - len(body))
            if not part:
                raise SystemExit("peer closed before complete chunk")
            body.extend(part)
    if args.output:
        with open(args.output, "wb") as output:
            output.write(body)
    print(f"received {len(body)} bytes for [{args.start},{args.end})")


if __name__ == "__main__":
    main()

