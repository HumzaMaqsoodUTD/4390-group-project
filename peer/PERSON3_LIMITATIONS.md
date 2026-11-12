# Person 3 Midterm Limitations

- The team repository was empty when this branch began. The peer now passes loopback integration against Persons 1 and 2's combined production tracker, including all four commands and full-file downloads.
- The mock-tracker tests ran on one Linux host over loopback. A real transfer between two physical machines, firewall configuration, reachable addressing, and full-file MD5 comparison remain unverified.
- The downloader supports concurrent requests, full-file checksum verification, empty files, timed metadata refresh, durable partial ranges, startup resume, and periodic retries. A physical two-machine transfer still needs testing.
- Partial bytes are kept private until final MD5 verification. Serving and advertising incomplete ranges is not implemented; only completed regular files are shared.
- Peer GET success framing follows the documented proposal; the team still needs to confirm the protocol for integration.
- Tracker response parsing follows the assignment frames and one-command-per-connection convention. Differences in the team tracker must be reconciled through integration tests rather than hidden in production fallbacks.
- The final 13-peer timed orchestration is outside this midterm contribution.

