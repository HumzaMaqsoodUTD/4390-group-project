#!/usr/bin/env python3
"""Crash/resume and timer regressions, using actual peer processes."""
import hashlib
import pathlib
import subprocess
import sys
import tempfile
import threading
import time

from download_test import (TrackerState, TrackerHandler, SourceState, SourceHandler,
                           running_server, configure, track, updates)


def wait_for(predicate, message, timeout=20):
    deadline = time.monotonic() + timeout
    while not predicate():
        if time.monotonic() > deadline:
            raise AssertionError(message)
        time.sleep(0.02)


def start(binary, root, output):
    return subprocess.Popen([binary, "--config-dir", str(root)], stdin=subprocess.PIPE,
                            stdout=output, stderr=subprocess.STDOUT, text=True)


def stop(process):
    if process.poll() is None:
        try:
            process.communicate("quit\n", timeout=12)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def check_diagnostics(path):
    text = path.read_text()
    for marker in ("ERROR: AddressSanitizer", "WARNING: ThreadSanitizer", "runtime error:"):
        assert marker not in text, text


def state_ranges(path):
    lines = path.read_text().splitlines(keepends=True)
    return [(int(parts[0]), int(parts[1])) for line in lines[1:]
            if line.endswith("\n") and len(parts := line.split()) == 3]


def test_crash_resume(binary, root, corrupt=False, broken_header=False, graceful=False):
    data = bytes(range(256)) * 2000 + b"last"
    state = TrackerState()
    source = SourceState(data, 0, len(data), delay=0.04)
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, source) as server:
        state.body_factory = lambda _: track(data, [(server.server_address[1], 0, len(data), int(time.time()))])
        config = root / ("graceful_resume" if graceful else "header_resume" if broken_header else
                         "corrupt_resume" if corrupt else "crash_resume")
        shared = configure(config, tracker.server_address[1])
        log_path = config / "peer.log"
        process = None
        with log_path.open("w") as output:
            try:
                process = start(binary, config, output)
                process.stdin.write("GET sample.bin.track\n")
                process.stdin.flush()
                key = hashlib.md5(b"sample.bin.track").hexdigest()
                journal = shared / ".downloads" / f"{key}.state"
                part = journal.with_suffix(".part")
                wait_for(lambda: journal.exists() and len(state_ranges(journal)) >= 16,
                         "no durable progress appeared")
                if graceful:
                    process.terminate()
                else:
                    process.kill()
                process.wait(timeout=12)
                if graceful:
                    assert process.returncode == 0, log_path.read_text()
                durable = set(state_ranges(journal))
                assert durable and sum(end - start for start, end in durable) < len(data)
                wait_for(lambda: source.stats.active == 0, "old source requests did not finish")
                with source.lock:
                    source.requests.clear()
                if corrupt:
                    damaged = min(durable)
                    with part.open("r+b") as stream:
                        stream.seek(damaged[0])
                        first = stream.read(1)
                        stream.seek(damaged[0])
                        stream.write(bytes([first[0] ^ 1]))
                    with journal.open("ab") as stream:
                        stream.write(b"torn-journal-tail")
                if broken_header:
                    with journal.open("r+b") as stream:
                        stream.write(b"broken header\n")
                process = start(binary, config, output)
                # No GET is sent: cached incomplete work must resume on startup.
                wait_for(lambda: (shared / "sample.bin").exists(), "startup recovery did not finish")
                stop(process)
                assert process.returncode == 0
                assert (shared / "sample.bin").read_bytes() == data
                assert ("restarting sample.bin:" if broken_header else "resuming sample.bin:") in log_path.read_text()
                repeated = durable.intersection(source.requests)
                assert repeated == (durable if broken_header else {damaged} if corrupt else set()), repeated
                assert not journal.exists() and not part.exists()
                assert not (config / "cache/sample.bin.track").exists()
                assert updates(state)
                check_diagnostics(log_path)
            finally:
                if process is not None:
                    stop(process)
    print("PASS SIGTERM cancels cleanly, preserves progress, and resumes on restart" if graceful else
          "PASS invalid checkpoint header restarts safely without trusting partial bytes" if broken_header else
          "PASS corrupted checkpoint range is re-fetched and torn journal tail is repaired" if corrupt else
          "PASS SIGKILL restart automatically resumes durable ranges without re-fetching them")


def test_timer_refresh(binary, root):
    data = bytes(range(256)) * 32
    gate = threading.Event()
    source = SourceState(data, 0, len(data), gate=gate)
    state = TrackerState()
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, source) as server:
        state.body_factory = lambda _: track(data, [(server.server_address[1], 0, len(data), int(time.time()))])
        config = root / "timer"
        shared = configure(config, tracker.server_address[1], interval=1)
        with (config / "peer.log").open("w") as output:
            process = start(binary, config, output)
            try:
                process.stdin.write("GET sample.bin.track\n")
                process.stdin.flush()
                assert source.requested.wait(5)
                wait_for(lambda: state.get_count >= 3, "refresh did not repeat across two blocked intervals", timeout=2.8)
                assert not (shared / "sample.bin").exists()
                assert not updates(state)
                gate.set()
                wait_for(lambda: (shared / "sample.bin").exists(), "timed transfer did not finish")
                stop(process)
                assert (shared / "sample.bin").read_bytes() == data
                assert len(source.requests) == len(set(source.requests))
                check_diagnostics(config / "peer.log")
            finally:
                gate.set()
                stop(process)
    print("PASS configured timer refreshes metadata during blocked in-flight requests")


def test_periodic_retry(binary, root):
    data = bytes(range(256)) * 12
    state = TrackerState()
    bad = SourceState(data, 0, len(data), mode="short", delay=0)
    good = SourceState(data, 0, len(data), delay=0)
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, bad) as bad_server, \
         running_server(SourceHandler, good) as good_server:
        state.body = track(data, [(bad_server.server_address[1], 0, len(data), int(time.time()))])
        config = root / "retry"
        shared = configure(config, tracker.server_address[1], interval=1)
        log_path = config / "peer.log"
        with log_path.open("w") as output:
            process = start(binary, config, output)
            try:
                process.stdin.write("GET sample.bin.track\n")
                process.stdin.flush()
                wait_for(lambda: "GET failed:" in log_path.read_text(), "first failure not observed")
                with state.lock:
                    state.body = track(data, [(good_server.server_address[1], 0, len(data), int(time.time()))])
                wait_for(lambda: (shared / "sample.bin").exists(), "periodic retry did not use new source")
                stop(process)
                assert (shared / "sample.bin").read_bytes() == data
                assert bad.requests and good.requests
                check_diagnostics(log_path)
            finally:
                stop(process)
    print("PASS failed cached downloads retry automatically at the configured interval")


def test_symlinks_not_advertised(binary, root):
    state = TrackerState()
    with running_server(TrackerHandler, state) as tracker:
        config = root / "symlink"
        shared = configure(config, tracker.server_address[1], interval=1)
        (config / "private.bin").write_bytes(b"not a complete shared file")
        (shared / "linked.bin").symlink_to(config / "private.bin")
        with (config / "peer.log").open("w") as output:
            process = start(binary, config, output)
            try:
                time.sleep(2.2)
                assert not updates(state), state.requests
            finally:
                stop(process)
            check_diagnostics(config / "peer.log")
    print("PASS periodic availability updates exclude symlinks to unverified data")


def test_person5_legacy_checkpoint(binary, root):
    data = bytes(range(256)) * 32
    digest = hashlib.md5(data).hexdigest()
    state = TrackerState()
    source = SourceState(data, 0, len(data), delay=0)
    with running_server(TrackerHandler, state) as tracker, \
         running_server(SourceHandler, source) as server:
        state.body = track(data, [(server.server_address[1], 0, len(data), int(time.time()))])
        config = root / "legacy"
        shared = configure(config, tracker.server_address[1])
        (config / "cache").mkdir()
        (config / "cache/sample.bin.track").write_bytes(state.body)
        staging = shared / ".downloads"
        staging.mkdir()
        part = staging / f"sample.bin.{digest}.part"
        journal = staging / f"sample.bin.{digest}.state"
        part.write_bytes(data[:1024])
        value = 14695981039346656037
        for byte in data[:1024]:
            value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
        journal.write_text(f"P2PSTATE1 {len(data)} {digest}\n0 1024 {value:016x}\n")
        with (config / "peer.log").open("w") as output:
            process = start(binary, config, output)
            try:
                wait_for(lambda: (shared / "sample.bin").exists(), "legacy checkpoint did not resume")
                stop(process)
                assert (shared / "sample.bin").read_bytes() == data
                assert source.requests and all(start >= 1024 for start, _ in source.requests)
                assert not part.exists() and not journal.exists()
                check_diagnostics(config / "peer.log")
            finally:
                stop(process)
    print("PASS Person 5's existing journal and staging filenames migrate without re-fetching saved bytes")


if __name__ == "__main__":
    binary = str(pathlib.Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="peer_recovery_") as name:
        root = pathlib.Path(name)
        test_crash_resume(binary, root)
        test_crash_resume(binary, root, corrupt=True)
        test_crash_resume(binary, root, broken_header=True)
        test_crash_resume(binary, root, graceful=True)
        test_timer_refresh(binary, root)
        test_periodic_retry(binary, root)
        test_symlinks_not_advertised(binary, root)
        test_person5_legacy_checkpoint(binary, root)
