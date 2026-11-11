# Sources and dependencies

Production peer code uses the C standard library and Linux POSIX interfaces for sockets, pthreads, files, and semaphores. It does not require a third-party runtime library.

The self-contained MD5 implementation follows the algorithm and constants published in [RFC 1321 The MD5 Message Digest Algorithm](https://www.rfc-editor.org/rfc/rfc1321). The code in this repository was written for this project rather than copied from the RFC reference implementation.

Test fixtures use only the Python 3 standard library. The progress report was generated with the Codex-provided `python-docx` and Pillow packages; these tools are not required to build or run the peer.
