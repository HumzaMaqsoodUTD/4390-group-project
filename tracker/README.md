# Tracker server

Build from the repository root with `make`, then run `(cd tracker && ./tracker)`.
The first line of `tracker/sconfig` is the listening port. The second is the
metadata directory, resolved relative to the tracker process's working directory.
The server creates that directory if needed and binds to all local IPv4 interfaces.

Each TCP connection has a detached POSIX thread. The thread reads one
angle-bracketed, newline-terminated request, invokes the matching handler,
and closes the socket after the reply. This works with the peer client's
write-side half-close. The request can arrive in several reads. The server
accepts CRLF and limits the command to 4,095 bytes excluding CR/LF. The socket
read and write inactivity timeouts are five seconds. Unknown commands and
malformed frames receive `<fail>`. Command-specific errors belong to the handlers.

## Person 2 integration

Implement the four functions in `include/tracker_handlers.h`. The tracker
passes the raw request, including angle brackets and excluding CR/LF, along
with the client socket and metadata directory. Validate all fields and
filenames in the handlers. Send the complete reply with `send_all` and
leave the socket open for the worker to close.

A single mutex serializes handler calls, including response writes, so
concurrent metadata reads and updates cannot race. Connection acceptance,
request reads, and dispatch parsing occur outside the mutex. The default
`src/handlers_stub.c` only identifies which route ran. For integration, replace
the default `HANDLERS` in the Makefile or build with:

```sh
make -B -C tracker HANDLERS=src/tracker_handlers.c
```

For GET, use the checksum of the exact metadata bytes between the BEGIN line
and the END marker, as documented in the repository's protocol decisions.

## Verification

`make -C tracker test` starts a temporary tracker with the development
handlers. It checks all four routes, fragmented requests, simultaneous
connections, malformed and oversized frames, early disconnects, and idle
timeouts. `make test` also runs the peer's existing tests.
