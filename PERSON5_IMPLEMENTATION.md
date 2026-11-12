# Person 5 — persistent download recovery and integration

## Implementation

- `peer/include/download_state.h` and `peer/src/download_state.c` retain the public journal API and `P2PSTATE1`/FNV-1a format. Local hashes detect accidental staged-byte changes; final whole-file MD5 remains authoritative.
- `peer/src/downloader.c` loads, validates, and merges recovered ranges before scheduling missing bytes. Data is synced before its journal record. Incomplete progress is retained; verified completion removes it.
- Per-download locks coordinate CLI and background workers. Startup resumes cached unfinished files automatically, and failed attempts retry at the configured interval. Metadata refresh also runs while requests are in flight.
- Checkpoint names now use a bounded hash key. Existing `<filename>.<md5>.part` and `.state` pairs migrate automatically after the old peer is stopped.
- Torn journal tails are trimmed before new records are appended. Corrupted chunks are re-fetched; an invalid identity header restarts only the untrusted hidden partial file. Symlink and FIFO journals are rejected.

## Run and verify

```sh
make
make -C peer test-recovery
make test
```

The recovery target runs both the C journal unit test and process-level restart/timer tests. The full suite also checks the integrated tracker and peer. Recovery tests include SIGKILL and SIGTERM, cached automatic startup, unchanged saved ranges, damaged bytes, torn/invalid journals, background retry, and compatibility with pre-existing Person 5 checkpoints. Linux and macOS are supported; native macOS normal/ASan/UBSan/TSan runs are documented in `docs/RECOVERY_VALIDATION.md`.

Do not remove `.downloads` between attempts. Partial data remains private until the completed file passes MD5. Serving/advertising incomplete ranges, the final 13-peer timed demonstration, and physical two-machine execution are not claimed complete. See `docs/TWO_MACHINE_DEMO.md` for the prepared two-computer procedure; a second accessible computer is still required.
