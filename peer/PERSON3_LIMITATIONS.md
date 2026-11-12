# Person 3 Midterm Limitations

- The team repository was empty when this branch began. The peer now passes loopback integration against Persons 1 and 2's combined production tracker, including all four commands and full-file downloads.
- The mock-tracker tests ran on one Linux host over loopback. A real transfer between two physical machines, firewall configuration, reachable addressing, and full-file MD5 comparison remain unverified.
- The downloader supports concurrent chunk requests and full-file checksum verification with the team's tracker; a two-machine transfer still needs testing. The downloader's zero-length peer-row parsing still prevents empty-file transfers from this tracker.
- Person 5's persisted partial ranges, restart recovery, and completion notifications are not implemented. The periodic updater currently advertises complete regular seed files only.
- Peer GET success framing follows the documented proposal; the team still needs to confirm the protocol for integration.
- Tracker response parsing follows the assignment frames and one-command-per-connection convention. Differences in the team tracker must be reconciled through integration tests rather than hidden in production fallbacks.
- The final 13-peer timed orchestration is outside this midterm contribution.

