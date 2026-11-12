# Sources and dependencies

Production peer code uses the C standard library, Linux/macOS socket/file/pthread interfaces, and per-download `flock` locks. It does not require a third-party runtime library. The two-machine launcher uses Python's standard library and macOS's built-in `ioreg` only for a hashed host identity; Linux uses its local machine-id file.

The Person 2 tracker module also uses the C standard library and POSIX file/pthread interfaces. It reuses the repository's MD5 and utility implementation in `peer/src/peer_utils.c`; no new third-party production dependency is required. Its command formats and metadata layout follow `project-CS4390-501.pdf` from the supplied `project-501.zip`. The incomplete `tracker.c`/RTF skeleton was inspected for the intended four-handler split; the module is implemented separately because the production tracker server belongs to Person 1. Tracker tests use Python's standard library and the existing peer tracker client.

The self-contained MD5 implementation follows the algorithm and constants published in [RFC 1321 The MD5 Message Digest Algorithm](https://www.rfc-editor.org/rfc/rfc1321). The code in this repository was written for this project rather than copied from the RFC reference implementation.

Test fixtures use only the Python 3 standard library. The progress report was generated with the Codex-provided `python-docx` and Pillow packages; these tools are not required to build or run the peer.
