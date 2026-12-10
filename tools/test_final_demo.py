#!/usr/bin/env python3
"""Offline launcher regressions; --network additionally runs real peers locally.

Local development evidence is explicitly marked non-physical.
"""
import argparse
import contextlib
import io
import json
from pathlib import Path
import socket
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

import final_demo as demo


class PreparationTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        self.config = demo.load_demo_config(demo.DEFAULT_CONFIG)

    def tearDown(self):
        self.temporary.cleanup()

    def args(self, role):
        tokens = [role, "--directory", str(self.root / role), "--prepare-only", "--skip-build"]
        tokens += ["--host-ip" if role == "machine-a" else "--machine-a-ip", "192.0.2.1"]
        result = demo.parser(self.config).parse_args(tokens)
        result.config = demo.DEFAULT_CONFIG
        return result

    def test_tracker_machine_has_no_peer_folders(self):
        args = self.args("machine-a")
        with contextlib.redirect_stdout(io.StringIO()):
            demo.run_machine_a(args)
        self.assertEqual(list((args.directory / "tracker/torrents").iterdir()), [])
        self.assertFalse(any(args.directory.glob("peer*")))
        self.assertEqual((args.directory / "tracker/sconfig").read_text().splitlines()[0], "39000")

    def test_all_thirteen_peers_and_exact_initial_files(self):
        args = self.args("machine-b")
        root = demo.prepare_directory(args, "machine-b")
        files = demo.expected_files(self.config)
        ports = []
        for number in range(1, 14):
            peer = root / f"peer{number}"
            actual = sorted(p.name for p in (peer / "shared").iterdir())
            expected = [files["small" if number == 1 else "large"].name] if number <= 2 else []
            self.assertEqual(actual, expected)
            self.assertEqual((peer / "clientThreadConfig.cfg").read_text().splitlines()[1], "192.0.2.1")
            ports.append((peer / "serverThreadConfig.cfg").read_text().splitlines()[0])
            self.assertEqual(int((peer / "uploadConfig.cfg").read_text()), self.config["upload_worker_limit"])
            expected_delay = str(self.config["wave2_chunk_delay_ms"]) if number >= 9 else "0"
            self.assertEqual((peer / "transferConfig.cfg").read_text().strip(), expected_delay)
        self.assertEqual(len(set(ports)), 13)
        for number, key in ((1, "small"), (2, "large")):
            self.assertEqual(demo.file_md5(root / f"peer{number}/shared" / files[key].name), files[key].md5)
        self.assertEqual(demo.prepare_directory(args, "machine-b"), root)
        (root / "machine-b-evidence.json").write_text('{"status":"failed"}')
        with self.assertRaises(RuntimeError):
            demo.prepare_directory(args, "machine-b")

    def test_clean_console_uses_real_source_and_success(self):
        peer = object.__new__(demo.ManagedProcess)
        peer.label = "Peer5"
        peer.create_command = "createtracker movie.bin 10 demo abc 192.0.2.2 39101"
        self.assertEqual(peer.visible_line("download segment: 1024 2048 movie.bin 192.0.2.2 39203"),
                         "Peer5 downloading 1024 to 2048 bytes of movie.bin from 192.0.2.2 39203")
        self.assertEqual(peer.visible_line("createtracker reply: <createtracker succ>"),
                         "Peer5: " + peer.create_command)
        self.assertIsNone(peer.visible_line("upload served client=192.0.2.2 file=movie.bin"))
        self.assertIsNone(peer.visible_line("peer> "))
        self.assertIn("fail", peer.visible_line("createtracker reply: <createtracker fail>"))

    def test_invalid_config_rejected(self):
        for changes in ({"small_file_name": "space name"}, {"large_file_bytes": -1},
                        {"seed_peer_base": 65535}, {"small_file_name": "../file"},
                        {"control_port": self.config["tracker_port"]}):
            path = self.root / "invalid.json"
            path.write_text(json.dumps(self.config | changes))
            with self.assertRaises(SystemExit):
                demo.load_demo_config(path)


def network_test(full_timing=False):
    """Actual production tracker and 13 peers; one host, never physical proof."""
    with tempfile.TemporaryDirectory(prefix="cs4390-local-demo-") as temp:
        root = Path(temp)
        config = demo.load_demo_config(demo.DEFAULT_CONFIG)
        # Reserve distinct ports while building the config; release before launch.
        held = []
        def reserve_block(count):
            for base in range(42000, 60000, 17):
                trial = []
                try:
                    for number in range(base, base + count):
                        sock = socket.socket()
                        trial.append(sock)
                        sock.bind(("127.0.0.1", number))
                    held.extend(trial)
                    return base
                except OSError:
                    for sock in trial:
                        sock.close()
            raise RuntimeError("cannot reserve local test ports")
        config.update(control_port=reserve_block(1), tracker_port=reserve_block(1),
                      seed_peer_base=reserve_block(2), machine_b_peer_base=reserve_block(11),
                      wave1_at_seconds=1, wave2_at_seconds=8, small_file_bytes=1024,
                      large_file_bytes=65536, minimum_large_seconds=2,
                      wave2_chunk_delay_ms=320, control_timeout_seconds=60)
        if full_timing:
            defaults = demo.load_demo_config(demo.DEFAULT_CONFIG)
            for key in ("wave1_at_seconds", "wave2_at_seconds", "small_file_bytes", "large_file_bytes", "minimum_large_seconds", "wave2_chunk_delay_ms", "control_timeout_seconds"):
                config[key] = defaults[key]
        path = root / "config.json"
        path.write_text(json.dumps(config))
        for sock in held:
            sock.close()
        common = ["--config", str(path), "--skip-build", "--development-same-host"]
        a = b = None
        with (root / "a.log").open("w") as a_log, (root / "b.log").open("w") as b_log:
            try:
                a = subprocess.Popen([sys.executable, str(Path(demo.__file__)), "machine-a", *common,
                                      "--host-ip", "127.0.0.1", "--directory", str(root / "a")],
                                     stdout=a_log, stderr=subprocess.STDOUT)
                deadline = time.monotonic() + 10
                while "Waiting on control port" not in (root / "a.log").read_text():
                    if a.poll() is not None or time.monotonic() > deadline:
                        raise AssertionError((root / "a.log").read_text())
                    time.sleep(0.05)
                b = subprocess.Popen([sys.executable, str(Path(demo.__file__)), "machine-b", *common,
                                      "--machine-a-ip", "127.0.0.1", "--directory", str(root / "b")],
                                     stdout=b_log, stderr=subprocess.STDOUT)
                b.wait(timeout=300)
                a.wait(timeout=10)
                assert a.returncode == b.returncode == 0, (root / "a.log").read_text()[-4000:] + (root / "b.log").read_text()[-6000:]
                for role in ("a", "b"):
                    evidence = json.loads((root / role / f"machine-{role}-evidence.json").read_text())
                    assert evidence["status"] == "passed" and not evidence["physical_two_machine"]
                evidence = json.loads((root / "b/machine-b-evidence.json").read_text())
                assert len(evidence["wave1_verified"]) == 6 and len(evidence["wave2_verified"]) == 5
                assert min(evidence["large_download_seconds"].values()) >= 2
                assert all(evidence["sources_after_seed_stop"].values())
                assert "completed failed" not in (root / "b.log").read_text()
                assert not list((root / "a").glob("peer*"))
                print(f"Observed large download durations: {evidence['large_download_seconds']}")
                print("PASS actual tracker + 13 peers, hashes, timing, and post-shutdown sources (one host only)")
            except BaseException:
                saved = demo.REPO / "demo/validation/latest-failure"
                if saved.exists():
                    shutil.rmtree(saved)
                shutil.copytree(root, saved)
                print(f"Failed rehearsal logs saved at {saved}", file=sys.stderr)
                raise
            finally:
                for process in (b, a):
                    if process and process.poll() is None:
                        process.terminate()
                        try:
                            process.wait(timeout=15)
                        except subprocess.TimeoutExpired:
                            process.kill()
                            process.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--network", action="store_true")
    parser.add_argument("--full-timing", action="store_true", help="run the actual 30/90-second waves and 80-second downloads")
    options = parser.parse_args()
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(PreparationTests)
    if not unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful():
        raise SystemExit(1)
    if options.network or options.full_timing:
        network_test(options.full_timing)
