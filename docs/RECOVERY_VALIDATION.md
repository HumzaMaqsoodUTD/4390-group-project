# Empty-file, refresh, and recovery validation

Implemented against main `6cfef32` and reconciled with `a7a5e60`, which added Person 5's recovery module. The downloader uses Person 5's journal API and preserves its existing `P2PSTATE1`/FNV-1a format.

## Behavior

- Real tracker `[0,0)` rows are accepted only for zero-byte files. Both the
  empty-file MD5 and cache cleanup are verified, and completion is advertised.
- Monotonic interval timers refresh verified tracker metadata during active
  requests, and source failures also request an updated snapshot. Workers keep
  their original peer list until they finish, then retain their completed ranges.
- Private partial bytes and range/checksum journals survive process exit or
  SIGKILL. Startup verifies saved ranges and requests only missing or damaged
  bytes. Torn records are trimmed; an invalid identity header restarts the
  untrusted partial file safely. Whole-file MD5 failure invalidates progress.
- A background worker scans cached unfinished trackers at startup and each
  configured interval. Per-download locks prevent duplicate writers. Graceful
  signal cancellation preserves committed progress and waits for active jobs.
- The peer's upload limit uses portable pthread synchronization. Linux and
  macOS are supported directly; the old external Mac test adapter is unnecessary.

Partial files remain private. Serving incomplete segments and the final timed
multi-peer orchestration are not included. The tracker still uses its documented
common expiry default; the wire format has no per-peer expiry negotiation.

## Verification on November 11–12, 2026

Host: macOS arm64, native C11/pthread build with strict warnings; no adapter.

```sh
make all test
```

The normal suite covers the 12 tracker handler/storage tests, connection tests,
the existing peer tests, empty-file integration with the real server, concurrent
full transfers, metadata checksums, cache cleanup, and restart persistence.

`peer/tests/recovery_test.py` additionally checks SIGKILL/resume without another
GET, no re-fetch of durable ranges, a damaged saved chunk, a torn journal tail,
an invalid journal header, graceful SIGTERM/resume, refresh during blocked
requests, periodic retry after a source becomes available, and exclusion of
symlinks from availability updates. A legacy-checkpoint integration test verifies migration without downloading saved bytes again, and Person 5's C unit test covers missing ranges, corruption, torn tails, identity mismatch, and special-file rejection.

ASan/UBSan and TSan builds of the peer/downloader callback harness and real
tracker run the peer and production integration suites. Recovery tests inspect
captured process diagnostics as well as final bytes and requested ranges.

The two-machine launcher's seed side was smoke-tested with the real tracker
and peer on this laptop's LAN address. Its receiver rejects the same machine
and creates no false passing evidence. Preparation and seed-only smoke tests
are not two-machine results.

## Physical demo still pending

No second computer or SSH access was supplied. This Mac has no configured SSH
host, and local SSH service discovery found no advertised peer. No remote
computer, cloud instance, or physical two-machine result was fabricated.

Use [TWO_MACHINE_DEMO.md](TWO_MACHINE_DEMO.md) with a second accessible computer.
The launcher produces host identities, actual CLI logs, and matching source/
destination hashes. A physical demo and native Linux runtime execution remain
unverified; process-crash tests also do not establish hardware power-loss safety.

## Final-demo branch update

The final-demo branch now includes journal-backed partial uploads and contiguous segment advertisements. Its synchronized runner uses a tracker-only Mac and an all-peers Mac. The current procedure is [FINAL_DEMO.md](FINAL_DEMO.md); earlier sections describe the original recovery implementation and historical verification.
