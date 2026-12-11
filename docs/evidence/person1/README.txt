Person 1 evidence
Threaded TCP tracker server

01 Worker threads
   serve_peers() accepts a TCP connection and hands it to a detached worker.
   The highlighted lines show thread setup, accept(), and pthread_create().

02 Request handling
   receive_request() assembles a newline-terminated command across TCP reads.
   It accepts CRLF and rejects oversized or malformed input.

03 Networking tests
   make -C tracker test-network passed on macOS with stub command handlers.
   Coverage includes routing, concurrent clients, fragmented requests,
   malformed input, early disconnects, and idle timeouts.

04 Live tracker
   Shared Person 1 and Person 2 integration on macOS. The threaded tracker
   processes CREATE, LIST, and GET over localhost TCP using the real metadata
   handlers. This demo covers tracker metadata on one machine.

01 and 02 are rendered excerpts from tracker/src/tracker.c in the supplied
main snapshot. 03 and 04 are macOS terminal screenshots.