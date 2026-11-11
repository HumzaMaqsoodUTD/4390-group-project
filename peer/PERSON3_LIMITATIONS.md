# Person 3 Midterm Limitations

- The team repository was empty when this branch began, so the peer has not yet been tested against Persons 1 and 2's tracker implementation.
- The mock-tracker tests ran on one Linux host over loopback. A real transfer between two physical machines, firewall configuration, reachable addressing, and full-file MD5 comparison remain unverified.
- Person 4's parallel downloader, scheduling, chunk assembly, and full-file checksum are not implemented here.
- Person 5's persisted partial ranges, restart recovery, and completion notifications are not implemented. The periodic updater currently advertises complete regular seed files only.
- Peer GET success framing is a documented proposal because the assignment specifies the 1,024-byte limit and invalid reply but not the successful binary framing. Person 4 must agree before integration.
- Tracker response parsing follows the assignment frames and one-command-per-connection convention. Differences in the team tracker must be reconciled through integration tests rather than hidden in production fallbacks.
- The final 13-peer timed orchestration is outside this midterm contribution.

