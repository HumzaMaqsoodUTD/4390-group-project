# Person 5 — persistent download recovery and integration

## Implemented
- `peer/include/download_state.h` and `peer/src/download_state.c`: append-only durable segment journal with file identity (size and MD5), byte-range records, per-range integrity checks, and missing-range calculation.
- `peer/src/downloader.c`: uses a deterministic `.downloads/<filename>.<md5>.part` staging file and companion `.state` journal; validates and restores completed ranges on restart; syncs bytes before recording progress; retains incomplete transfers; removes the journal and staging file after a successful final MD5 check and publication.
- `peer/tests/download_state_test.c`: verifies journal reload, missing-range detection, and rejection of corrupted staged bytes.
- Updated peer Makefile and `.gitignore`.

## Run
```sh
make
make -C peer test-recovery
make test
```
Run peers as described in `peer/README.md`. Interrupt a download, restart the same peer with the same shared directory, and repeat the GET/download command. The downloader prints `restored N persisted segments` when a valid journal is found. Do not delete the `.downloads` directory between attempts.

## Testing notes
- Build and new recovery unit test pass in this environment.
- The repository's pre-existing `peer/tests/download_test.py` asserts that failed downloads leave an empty `.downloads` directory. That expectation is now intentionally outdated: interrupted downloads **must** retain their staged data and journal for recovery. This legacy test requires updating before the full suite can pass.
- No two-machine demo or 13-peer timed demonstration has been performed. Actual IP addresses, network access, team member names, and live screenshots are still needed.

## Limitations
- State is tied to filename, size, and expected MD5. Journals are not shared across different directories or machines.
- The downloader retries only when the user reissues the download command; automatic recovery at process startup is not yet implemented.
- Completed segments are journaled, but partial segment advertisement to the tracker is not integrated.
- The 13-peer timed starter script and final report require coordination with the team and are not yet complete.
