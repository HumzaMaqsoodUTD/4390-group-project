#!/usr/bin/env python3
"""Person 2 command/storage tests; TCP listener below is ONLY a test fixture.

No Person 1 server is implemented here. ctypes releases the GIL during calls,
so concurrent tests exercise the C mutex with real simultaneous threads.
"""
import concurrent.futures
import ctypes
import hashlib
import os
import pathlib
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import unittest

LIBRARY = ctypes.CDLL(str(pathlib.Path(sys.argv.pop(1)).resolve()))
PROBE = pathlib.Path(sys.argv.pop(1)).resolve()
UNIT_ONLY = "--unit-only" in sys.argv
if UNIT_ONLY:
    sys.argv.remove("--unit-only")
LIBRARY.tracker_store_open.argtypes = [ctypes.c_char_p, ctypes.c_uint]
LIBRARY.tracker_store_open.restype = ctypes.c_void_p
LIBRARY.tracker_store_close.argtypes = [ctypes.c_void_p]
LIBRARY.tracker_store_close.restype = None
LIBRARY.tracker_reply_free.argtypes = [ctypes.c_void_p]
LIBRARY.tracker_reply_free.restype = None
for name in ("tracker_dispatch", "handleCreateTracker", "handleUpdateTracker",
             "handleList", "handleGetTracker"):
    fn = getattr(LIBRARY, name)
    fn.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t,
                   ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_size_t)]
    fn.restype = ctypes.c_int

MD5 = hashlib.md5(b"0123456789").hexdigest()


class HandlerTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="person2_tracker_")
        self.directory = pathlib.Path(self.temp.name) / "torrents"
        self.store = LIBRARY.tracker_store_open(str(self.directory).encode(), 900)
        self.assertTrue(self.store)

    def tearDown(self):
        LIBRARY.tracker_store_close(self.store)
        self.temp.cleanup()

    def command(self, request, handler="tracker_dispatch"):
        if isinstance(request, str):
            request = request.encode("ascii")
        reply = ctypes.c_void_p()
        length = ctypes.c_size_t()
        result = getattr(LIBRARY, handler)(self.store, request, len(request),
                                         ctypes.byref(reply), ctypes.byref(length))
        try:
            self.assertEqual(result, 0)
            self.assertTrue(reply.value)
            return ctypes.string_at(reply, length.value)
        finally:
            LIBRARY.tracker_reply_free(reply)

    def create(self, name="sample.bin", description="a_test_file", size=10):
        return self.command(f"<createtracker {name} {size} {description} {MD5} 127.0.0.1 40001>\n")

    def update(self, start=0, end=10, port=40002, name="sample.bin"):
        return self.command(f"<updatetracker {name} {start} {end} 127.0.0.1 {port}>\n")

    def path(self, name="sample.bin"):
        return self.directory / (name + ".track")

    def rows(self):
        return [line.split(":") for line in self.path().read_text().splitlines()
                if line.startswith("127.0.0.1:")]

    def get_body(self, response):
        begin = b"<REP GET BEGIN>\n"
        self.assertTrue(response.startswith(begin), response)
        body, end = response[len(begin):].rsplit(b"<REP GET END ", 1)
        self.assertEqual(end, hashlib.md5(body).hexdigest().encode() + b">\n")
        return body

    def test_create_duplicate_and_persistence(self):
        before = int(time.time())
        self.assertEqual(self.create(), b"<createtracker succ>\n")
        original = self.path().read_bytes()
        self.assertIn(b"Filename: sample.bin\nFilesize: 10\nDescription: a test file\n", original)
        self.assertIn(f"MD5: {MD5}\n".encode(), original)
        seed = self.rows()[0]
        self.assertEqual(seed[:4], ["127.0.0.1", "40001", "0", "10"])
        self.assertGreaterEqual(int(seed[4]), before)
        self.assertLessEqual(int(seed[4]), int(time.time()))
        self.assertEqual(self.create(size=99), b"<createtracker ferr>\n")
        self.assertEqual(self.path().read_bytes(), original)
        LIBRARY.tracker_store_close(self.store)
        self.store = LIBRARY.tracker_store_open(str(self.directory).encode(), 0)
        self.assertTrue(self.store)
        self.assertEqual(self.get_body(self.command("<GET sample.bin.track>\n")), original)
        self.assertEqual(list(self.directory.glob("*.tmp")), [])

    def test_optional_description_and_empty_file(self):
        self.assertEqual(self.command(f"<createtracker empty 0 {MD5} 127.0.0.1 1>\n"),
                         b"<createtracker succ>\n")
        self.assertIn(b"Description: \n", self.path("empty").read_bytes())
        self.assertEqual(self.update(0, 0, name="empty"), b"<updatetracker empty succ>\n")

    def test_update_refresh_multiple_segments_and_expiry(self):
        self.create()
        self.assertEqual(self.update(0, 3), b"<updatetracker sample.bin succ>\n")
        self.assertEqual(self.update(7, 10), b"<updatetracker sample.bin succ>\n")
        # Make the seed expired and one existing segment older but still live.
        lines = self.path().read_text().splitlines(keepends=True)
        now = int(time.time())
        for i, line in enumerate(lines):
            if line.startswith("127.0.0.1:40001:"):
                lines[i] = line.rsplit(":", 1)[0] + ":0\n"
            elif line.startswith("127.0.0.1:40002:0:3:"):
                lines[i] = line.rsplit(":", 1)[0] + f":{now - 10}\n"
        self.path().write_text("".join(lines))
        self.assertEqual(self.update(0, 3), b"<updatetracker sample.bin succ>\n")
        rows = self.rows()
        self.assertEqual(len(rows), 2)
        refreshed = next(row for row in rows if row[2:4] == ["0", "3"])
        self.assertGreaterEqual(int(refreshed[4]), now)
        self.assertTrue(any(row[2:4] == ["7", "10"] for row in rows))
        self.assertEqual(self.update(0, 10, name="missing"), b"<updatetracker missing ferr>\n")

    def test_list_get_sort_comments_and_repeated_calls(self):
        self.assertEqual(self.command("<REQ LIST>\n"), b"<REP LIST 0>\n<REP LIST END>\n")
        self.create("z.bin")
        self.create("a.bin")
        self.path("a.bin").write_bytes(b"# leading comment\n" + self.path("a.bin").read_bytes())
        (self.directory / "ignored.txt").write_text("not metadata")
        expected = (f"<REP LIST 2>\n<1 a.bin 10 {MD5}>\n<2 z.bin 10 {MD5}>\n"
                    "<REP LIST END>\n").encode()
        for _ in range(3):
            self.assertEqual(self.command("<REQ LIST>\n"), expected)
        self.assertEqual(self.get_body(self.command("<GET a.bin.track >\n")),
                         self.path("a.bin").read_bytes())
        self.assertEqual(self.command("<GET absent.track>\n"), b"<REP GET fail>\n")

    def test_invalid_arguments_do_not_change_metadata(self):
        self.create()
        original = self.path().read_bytes()
        invalid_creates = [
            f"<createtracker ../escape 10 x {MD5} 127.0.0.1 1>\n",
            f"<createtracker bad -1 x {MD5} 127.0.0.1 1>\n",
            f"<createtracker bad 18446744073709551616 x {MD5} 127.0.0.1 1>\n",
            "<createtracker bad 10 x not_md5 127.0.0.1 1>\n",
            f"<createtracker bad 10 x {MD5} not_an_ip 1>\n",
            f"<createtracker bad 10 x {MD5} 127.0.0.1 0>\n",
            f"<createtracker bad 10 x {MD5} 127.0.0.1 65536>\n",
            "<createtracker>\n",
        ]
        for request in invalid_creates:
            with self.subTest(request=request):
                self.assertEqual(self.command(request), b"<createtracker fail>\n")
        for start, end, port in [(-1, 10, 2), (0, 11, 2), (5, 5, 2), (8, 7, 2), (0, 5, 0)]:
            self.assertEqual(self.update(start, end, port), b"<updatetracker sample.bin fail>\n")
        self.assertEqual(self.path().read_bytes(), original)
        self.assertEqual(sorted(p.name for p in self.directory.iterdir()), ["sample.bin.track"])
        for request in [b"", b"<REQ LIST>", b"<REQ LIST>\n<REQ LIST>\n",
                        b"<GET sample.bin.track\x00>\n", b"x" * 2049, b"<nonsense>\n"]:
            self.assertNotIn(b"succ", self.command(request))
        for name in ["../sample.bin.track", "/sample.bin.track", "sample.bin"]:
            self.assertEqual(self.command(f"<GET {name}>\n"), b"<REP GET fail>\n")

    def test_corruption_and_special_files(self):
        self.create()
        broken = self.path().read_bytes().replace(b"Filesize: 10", b"Filesize: nope")
        self.path().write_bytes(broken)
        self.assertEqual(self.update(), b"<updatetracker sample.bin fail>\n")
        self.assertEqual(self.command("<GET sample.bin.track>\n"), b"<REP GET fail>\n")
        self.assertEqual(self.command("<REQ LIST>\n"), b"<REP LIST fail>\n")
        self.assertEqual(self.path().read_bytes(), broken)
        self.path().unlink()
        outside = pathlib.Path(self.temp.name) / "outside"
        outside.write_text("must not change")
        self.path().symlink_to(outside)
        self.assertEqual(self.create(), b"<createtracker ferr>\n")
        self.assertEqual(self.update(), b"<updatetracker sample.bin fail>\n")
        self.assertEqual(self.command("<GET sample.bin.track>\n"), b"<REP GET fail>\n")
        self.assertEqual(outside.read_text(), "must not change")
        self.path().unlink()
        os.mkfifo(self.path())
        self.assertEqual(self.command("<GET sample.bin.track>\n"), b"<REP GET fail>\n")

    def test_custom_expiry_and_optional_metadata_description(self):
        LIBRARY.tracker_store_close(self.store)
        self.store = LIBRARY.tracker_store_open(str(self.directory).encode(), 5)
        self.assertTrue(self.store)
        self.create()
        lines = self.path().read_text().splitlines(keepends=True)
        self.path().write_text("".join(
            line.rsplit(":", 1)[0] + f":{int(time.time()) - 6}\n"
            if line.startswith("127.0.0.1:") else line
            for line in lines if not line.startswith("Description:")
        ))
        self.get_body(self.command("<GET sample.bin.track>\n"))
        self.assertEqual(self.update(), b"<updatetracker sample.bin succ>\n")
        self.assertEqual(len(self.rows()), 1)
        self.assertEqual(self.rows()[0][1], "40002")

    def test_storage_write_failure_preserves_original(self):
        self.create()
        original = self.path().read_bytes()
        self.directory.chmod(0o555)
        try:
            if os.access(self.directory, os.W_OK):
                self.skipTest("current user can write read-only directories")
            self.assertEqual(self.create("new.bin"), b"<createtracker fail>\n")
            self.assertEqual(self.update(), b"<updatetracker sample.bin fail>\n")
            self.assertEqual(self.path().read_bytes(), original)
        finally:
            self.directory.chmod(0o755)

    def test_concurrent_creates_updates_and_reads(self):
        with concurrent.futures.ThreadPoolExecutor(max_workers=16) as pool:
            replies = list(pool.map(lambda _: self.create(), range(32)))
        self.assertEqual(replies.count(b"<createtracker succ>\n"), 1)
        self.assertEqual(replies.count(b"<createtracker ferr>\n"), 31)

        def worker(i):
            self.assertEqual(self.update(0, 10, 41000 + i), b"<updatetracker sample.bin succ>\n")
            self.get_body(self.command("<GET sample.bin.track>\n"))
            self.assertIn(b"<REP LIST 1>\n", self.command("<REQ LIST>\n"))

        with concurrent.futures.ThreadPoolExecutor(max_workers=16) as pool:
            list(pool.map(worker, range(64)))
        self.assertEqual(len(self.rows()), 65)
        self.assertEqual(len(set(tuple(row[:4]) for row in self.rows())), 65)
        self.assertEqual(list(self.directory.glob("*.tmp")), [])

    def test_named_handlers(self):
        self.assertEqual(self.command(
            f"<createtracker sample.bin 10 test {MD5} 127.0.0.1 40001>\n",
            "handleCreateTracker"), b"<createtracker succ>\n")
        self.assertEqual(self.command("<updatetracker sample.bin 0 10 127.0.0.1 40001>\n",
                                      "handleUpdateTracker"), b"<updatetracker sample.bin succ>\n")
        self.assertIn(b"<REP LIST 1>\n", self.command("<REQ LIST>\n", "handleList"))
        self.get_body(self.command("<GET sample.bin.track>\n", "handleGetTracker"))

    def test_existing_peer_client_over_socketpair(self):
        self.create()
        self.update(0, 3)
        cache = pathlib.Path(self.temp.name) / "cache"
        cache.mkdir()
        bridge = PROBE.with_name("peer_client_bridge")
        result = subprocess.run([str(bridge), str(self.directory), str(cache),
                                 "sample.bin.track"], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("cached verified tracker metadata:", result.stdout)
        self.assertIn("<REP LIST 1>", result.stdout)
        self.assertEqual((cache / "sample.bin.track").read_bytes(), self.path().read_bytes())

    @unittest.skipIf(UNIT_ONLY, "unit-only run: TCP compatibility test requires socket binding")
    def test_existing_peer_client_over_tcp(self):
        store_command = self.command

        class Handler(socketserver.BaseRequestHandler):
            def handle(self):
                self.request.settimeout(5)
                frame = bytearray()
                while b"\n" not in frame and len(frame) <= 2048:
                    data = self.request.recv(2049 - len(frame))
                    if not data:
                        break
                    frame.extend(data)
                self.request.sendall(store_command(bytes(frame)))

        self.create()
        self.update(0, 3)
        cache = pathlib.Path(self.temp.name) / "cache"
        cache.mkdir()
        with socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler) as server:
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            try:
                result = subprocess.run([str(PROBE), str(server.server_address[1]),
                                         str(cache), "sample.bin.track"],
                                        capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("cached verified tracker metadata:", result.stdout)
                self.assertIn("<REP LIST 1>", result.stdout)
                self.assertEqual((cache / "sample.bin.track").read_bytes(), self.path().read_bytes())
            finally:
                server.shutdown()
                thread.join(timeout=5)


if __name__ == "__main__":
    unittest.main(verbosity=2)
