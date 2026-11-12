#!/usr/bin/env python3
"""Real Person 1 server + Person 2 store + Person 3/4 peer integration."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def wait_for(predicate, message):
    deadline = time.monotonic() + 10
    while not predicate():
        if time.monotonic() >= deadline:
            raise AssertionError(message)
        time.sleep(0.03)


def listening(port):
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=0.1):
            return True
    except OSError:
        return False


def request(port, frame):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as sock:
        sock.sendall(frame)
        sock.shutdown(socket.SHUT_WR)
        reply = bytearray()
        while part := sock.recv(4096):
            reply.extend(part)
        return bytes(reply)


def configure(root, tracker_port):
    root.mkdir()
    (root / "shared").mkdir()
    port = free_port()
    (root / "clientThreadConfig.cfg").write_text(f"{tracker_port}\n127.0.0.1\n900\n")
    (root / "serverThreadConfig.cfg").write_text(f"{port}\nshared\n")
    return port


def check_get(reply):
    begin = b"<REP GET BEGIN>\n"
    assert reply.startswith(begin), reply[:100]
    body, end = reply[len(begin):].rsplit(b"<REP GET END ", 1)
    assert end == hashlib.md5(body).hexdigest().encode() + b">\n"
    return body


def run(tracker_binary, peer_binary):
    data = bytes(range(256)) * 33 + b"\x00\xffintegration-tail"
    digest = hashlib.md5(data).hexdigest()
    with tempfile.TemporaryDirectory(prefix="real_tracker_") as name:
        root = Path(name)
        tracker_port = free_port()
        metadata_dir = root / "torrents"
        config = root / "sconfig"
        config.write_text(f"{tracker_port}\n{metadata_dir}\n")
        tracker_log = (root / "tracker.log").open("w")

        def start_tracker():
            process = subprocess.Popen([tracker_binary, str(config)], cwd=root,
                                       stdout=tracker_log, stderr=subprocess.STDOUT)
            wait_for(lambda: process.poll() is not None or listening(tracker_port),
                     "tracker did not start")
            assert process.poll() is None, (root / "tracker.log").read_text()
            return process

        tracker = start_tracker()
        seed = None
        seed_log = (root / "seed.log").open("w")
        try:
            seed_root = root / "seed"
            seed_port = configure(seed_root, tracker_port)
            (seed_root / "shared/sample.bin").write_bytes(data)
            seed = subprocess.Popen([peer_binary, "--config-dir", str(seed_root)],
                                    stdin=subprocess.PIPE, stdout=seed_log,
                                    stderr=subprocess.STDOUT, text=True)
            wait_for(lambda: seed.poll() is not None or listening(seed_port), "seed did not start")
            assert seed.poll() is None
            create = (f"<createtracker sample.bin {len(data)} integration {digest} "
                      f"127.0.0.1 {seed_port}>\n").encode()
            update = f"<updatetracker sample.bin 0 {len(data)} 127.0.0.1 {seed_port}>\n".encode()
            seed.stdin.write(create.decode() + update.decode() + "REQ LIST\n")
            seed.stdin.flush()
            wait_for(lambda: "<REP LIST END>" in (root / "seed.log").read_text(),
                     "manual peer tracker commands did not complete")
            seed_output = (root / "seed.log").read_text()
            assert "<createtracker succ>" in seed_output, seed_output
            assert "<updatetracker sample.bin succ>" in seed_output, seed_output
            assert "<REP LIST 1>" in seed_output, seed_output
            assert request(tracker_port, create) == b"<createtracker ferr>\n"
            assert request(tracker_port, b"<updatetracker missing 0 1 127.0.0.1 1>\n") == \
                b"<updatetracker missing ferr>\n"
            cached_body = check_get(request(tracker_port, b"<GET sample.bin.track>\n"))
            assert cached_body == (metadata_dir / "sample.bin.track").read_bytes()
            print("PASS real tracker: manual peer CREATE/UPDATE/LIST, GET framing and MD5, protocol errors")

            receivers = [root / "receiver1", root / "receiver2"]
            for receiver in receivers:
                configure(receiver, tracker_port)

            def download(receiver):
                result = subprocess.run([peer_binary, "--config-dir", str(receiver)],
                                        input="REQ LIST\nGET sample.bin.track\nquit\n",
                                        text=True, capture_output=True, timeout=30)
                output = result.stdout + result.stderr
                assert result.returncode == 0 and "download complete:" in output, output
                actual = (receiver / "shared/sample.bin").read_bytes()
                assert actual == data and hashlib.md5(actual).hexdigest() == digest
                assert not (receiver / "cache/sample.bin.track").exists()
                assert "completed reply: <updatetracker sample.bin succ>" in output, output

            with ThreadPoolExecutor(max_workers=2) as pool:
                list(pool.map(download, receivers))
            rows = [row for row in (metadata_dir / "sample.bin.track").read_text().splitlines()
                    if row.startswith("127.0.0.1:")]
            assert len(rows) == 3, rows
            print(f"PASS two concurrent real-peer downloads: matching MD5 {digest}, cache cleanup, completion updates")

            # Size limits include LF; CRLF is normalized before dispatch.
            maximum = b"<GET " + b"x" * 2041 + b">\n"
            assert len(maximum) == 2048
            assert request(tracker_port, maximum) == b"<REP GET fail>\n"
            assert request(tracker_port, maximum[:-1] + b"\r\n") == b"<REP GET fail>\n"
            assert request(tracker_port, maximum[:-2] + b"x>\n") == b"<fail>\n"
            assert request(tracker_port, b"<REQ LIST>\r\n").startswith(b"<REP LIST 1>\n")
            print("PASS server/store framing agreement: 2048-byte limit and CRLF normalization")

            competing = create.replace(b" sample.bin ", b" racing.bin ")
            with ThreadPoolExecutor(max_workers=16) as pool:
                replies = list(pool.map(lambda _: request(tracker_port, competing), range(32)))
            assert replies.count(b"<createtracker succ>\n") == 1
            assert replies.count(b"<createtracker ferr>\n") == 31

            def update_and_read(index):
                frame = f"<updatetracker racing.bin 0 1 127.0.0.1 {41000 + index}>\n".encode()
                assert request(tracker_port, frame) == b"<updatetracker racing.bin succ>\n"
                check_get(request(tracker_port, b"<GET racing.bin.track>\n"))

            with ThreadPoolExecutor(max_workers=16) as pool:
                list(pool.map(update_and_read, range(64)))
            race_path = metadata_dir / "racing.bin.track"
            assert sum(line.startswith("127.0.0.1:") for line in race_path.read_text().splitlines()) == 65
            race_path.unlink()
            print("PASS real TCP contention: 32 competing creates and 64 updates with interleaved GETs")

            # Exercise the previously broken metadata-lock/socket-I/O boundary.
            large = metadata_dir / "large.bin.track"
            large.write_bytes(cached_body.replace(b"Filename: sample.bin", b"Filename: large.bin") +
                              (b"# " + b"x" * 250 + b"\n") * 1900)
            assert large.stat().st_size < 512 * 1024
            slow_clients = []
            try:
                for _ in range(2):
                    slow = socket.socket()
                    slow.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
                    slow.settimeout(2)
                    slow.connect(("127.0.0.1", tracker_port))
                    slow.sendall(b"<GET large.bin.track>\n")
                    slow.shutdown(socket.SHUT_WR)
                    slow_clients.append(slow)
                    time.sleep(0.1)
                started = time.monotonic()
                assert request(tracker_port, b"<REQ LIST>\n").startswith(b"<REP LIST 2>\n")
                assert request(tracker_port, update) == b"<updatetracker sample.bin succ>\n"
                assert time.monotonic() - started < 2
            finally:
                for slow in slow_clients:
                    slow.close()
            large.unlink()
            print("PASS slow GET readers do not block unrelated LIST or UPDATE")

            metadata_path = metadata_dir / "sample.bin.track"
            lines = metadata_path.read_text().splitlines(keepends=True)
            metadata_path.write_text("".join(
                line.rsplit(":", 1)[0] + ":0\n"
                if line.startswith(f"127.0.0.1:{seed_port}:") else line for line in lines))
            assert request(tracker_port, b"<updatetracker sample.bin 0 1 127.0.0.1 40002>\n") == \
                b"<updatetracker sample.bin succ>\n"
            assert f"127.0.0.1:{seed_port}:" not in metadata_path.read_text()
            before_restart = metadata_path.read_bytes()
            tracker.terminate()
            tracker.wait(timeout=5)
            tracker = start_tracker()
            assert check_get(request(tracker_port, b"<GET sample.bin.track>\n")) == before_restart
            assert request(tracker_port, b"<REQ LIST>\n").startswith(b"<REP LIST 1>\n")
            print("PASS real server peer expiry on UPDATE and persistent metadata after restart")

            empty_md5 = hashlib.md5(b"").hexdigest()
            empty_create = f"<createtracker empty.bin 0 empty {empty_md5} 127.0.0.1 {seed_port}>\n".encode()
            assert request(tracker_port, empty_create) == b"<createtracker succ>\n"
            empty_root = root / "empty_receiver"
            configure(empty_root, tracker_port)
            empty_result = subprocess.run([peer_binary, "--config-dir", str(empty_root)],
                                          input="GET empty.bin.track\nquit\n", text=True,
                                          capture_output=True, timeout=15)
            empty_output = empty_result.stdout + empty_result.stderr
            assert empty_result.returncode == 0 and "download complete:" in empty_output, empty_output
            assert (empty_root / "shared/empty.bin").read_bytes() == b""
            assert not (empty_root / "cache/empty.bin.track").exists()
            assert "completed reply: <updatetracker empty.bin succ>" in empty_output
            assert sum(line.startswith("127.0.0.1:") for line in
                       (metadata_dir / "empty.bin.track").read_text().splitlines()) == 2
            print("PASS empty file: real [0,0) seed metadata, verified zero-byte publish, cache cleanup and update")
        finally:
            if seed is not None and seed.poll() is None:
                try:
                    seed.communicate("quit\n", timeout=10)
                except subprocess.TimeoutExpired:
                    seed.kill()
                    seed.wait()
            if tracker.poll() is None:
                tracker.terminate()
                tracker.wait(timeout=5)
            tracker_log.close()
            seed_log.close()
        diagnostics = (root / "tracker.log").read_text() + (root / "seed.log").read_text()
        for marker in ("ERROR: AddressSanitizer", "WARNING: ThreadSanitizer", "runtime error:"):
            assert marker not in diagnostics, diagnostics
    print("NOTE: actual server/store/peer implementations; one host over loopback, not two-machine proof")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(f"usage: {sys.argv[0]} tracker-binary peer-binary")
    run(str(Path(sys.argv[1]).resolve()), str(Path(sys.argv[2]).resolve()))
