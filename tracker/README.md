# Threaded tracker server and persistent metadata

This module implements `createtracker`, `updatetracker`, `REQ LIST`, and
`GET filename.track` in C with POSIX threads and files. It builds as
`libtracker.a`, linked into Person 1's `tracker` executable. The server reads
the port and metadata directory from `sconfig`, creates the directory if needed,
and hands each TCP connection to a detached pthread worker.

## Build and test

```sh
make -C tracker
make -C tracker test
(cd tracker && ./tracker)
```

`make` and `make test` at the repository root also include this module and the
Person 3/4 peer. The complete peer targets Linux. The tracker and its module
tests also build on macOS. `make -C tracker test-integration` builds the peer
and exercises the actual server, store, and peer implementations together.

The first two lines of `sconfig` are the listening port and metadata directory.
Relative directory paths resolve from the tracker's working directory. The
server binds all local IPv4 interfaces. Requests may arrive in fragments;
CRLF is normalized to LF and the complete normalized frame is limited to 2,048
bytes. Each connection carries one command and closes after its reply. Socket
read/write inactivity timeouts are five seconds. Invalid transport frames
receive `<fail>\n`. Test-only `DEV-STUB` replies are not used in production.

When the environment prohibits binding listening sockets, run:

```sh
make -C tracker test-unit
```

This explicitly skips only the TCP test. It still runs the C handler/storage
tests and exercises Person 3's unchanged `tracker_client.c` over local socket
pairs, including LIST parsing, GET framing, MD5 verification, and atomic cache
creation. The full suite adds a loopback TCP fixture and the same peer client.
Those two adapters remain tests; `test-integration` separately exercises the
production threaded server and real peer processes.

## Server/module interface

The integrated server already follows this interface. Networking-only tests
use `tests/handlers_stub.c`; the normal executable links `src/tracker_handlers.c`.

Include `tracker/include/tracker_handlers.h`, link `tracker/libtracker.a` with
`-pthread`, and create one store from the torrents-directory value read from
`sconfig`:

```c
tracker_store_t *store = tracker_store_open(torrents_directory, 900);
if (store == NULL) {
    perror("tracker_store_open");
    /* Abort startup. */
}
```

Share this pointer with every worker thread. After receiving one complete
newline-terminated frame, a worker can use the common dispatcher:

```c
char *reply = NULL;
size_t reply_length = 0;
if (tracker_dispatch(store, request, request_length,
                     &reply, &reply_length) == 0) {
    if (send_all(client_fd, reply, reply_length) != 0) {
        perror("tracker reply");
    }
} else {
    fprintf(stderr, "cannot build tracker reply\n");
}
tracker_reply_free(reply);
close(client_fd);
```

`send_all` is available in `peer/include/peer_utils.h` and is linked into the
archive from the existing shared utility implementation. The worker sets
socket timeouts and the server ignores `SIGPIPE`, as Person 3's peer does.
The dispatcher never reads from, sends to, or closes sockets. Receive TCP frames
in a loop, not with a single `read`, and enforce `TRACKER_REQUEST_LIMIT` (2,048
bytes). Each connection carries one command and must close after the reply.

Alternative callers can use `handleCreateTracker`,
`handleUpdateTracker`, `handleList`, or `handleGetTracker` instead; all accept
the same full-frame arguments and return the same allocated response.
Return value `0` means a reply was built, including protocol error replies.
Return value `-1` means an API, allocation, or locking failure prevented a reply;
outputs are then NULL and zero. Call `tracker_store_close(store)` only after
all workers finish.

The store's mutex protects all reads, list snapshots, and read/modify/write
operations. No additional caller lock is required. Socket I/O happens after
the mutex is released. Use one store per directory in a single threaded server
process. A fork-based server or multiple tracker processes need process-shared
locking before using this module.

## Command behavior

| Request | Successful reply | Defined command errors |
| --- | --- | --- |
| `<createtracker filename size description md5 ip port>\n` | `<createtracker succ>\n` | `ferr` if the path already exists; `fail` for invalid data or storage failures |
| `<updatetracker filename start end ip port>\n` | `<updatetracker filename succ>\n` | `ferr` if metadata is missing; `fail` for invalid data or read/write failures |
| `<REQ LIST>\n` | `<REP LIST N>\n`, numbered filename/size/shared-file-MD5 rows, `<REP LIST END>\n` | See assumptions below |
| `<GET filename.track>\n` | `<REP GET BEGIN>\n`, exact stored bytes, `<REP GET END metadataMD5>\n` | See assumptions below |

Tracker metadata is named `original-filename.track`, including the original
extension, e.g. `movie1.avi.track`. Creation saves the four headers, the seed's
full `[0, filesize)` range, and the server's Unix timestamp. Description tokens
use underscores for spaces, as in the assignment example; the description
argument can also be omitted entirely. A zero-byte file uses range `[0, 0)`.

Update identifies a row by IP, port, start, and end. Exact repeats refresh that
row without duplicates. Different ranges for one endpoint coexist, so partial
downloaders can advertise separate completed segments. Changed/overlapping
ranges remain separate; they are not silently merged. Rows at least the expiry
interval old are removed on a successful update to that tracker file. The
default is 900 seconds; Person 1 can pass a different common interval. The wire
format has no per-peer update interval, so all peers must use the agreed value.

LIST sorts by tracker filename and reports original shared filenames, not
`.track` filenames. Comments beginning with `#`, blank lines, and an absent
Description header are accepted when loading metadata. UPDATE rewrites valid
metadata into the canonical four-header format and regenerates the peer-list
comment. GET preserves and hashes the stored bytes, including comments and the
final newline. Its checksum is different from the shared-file `MD5:` header.

Writes use a temporary file in the same directory, complete writes, `fsync`,
then atomic publication. CREATE never overwrites an existing path. UPDATE
publishes a complete replacement. Files persist across store/server restarts;
no in-memory index is required. These operations prevent partial-file reads;
they do not guarantee directory-entry durability after sudden power loss.

## Explicit assumptions and limits

- The assignment does not define LIST/GET failure frames. This module returns
  `<REP LIST fail>\n` and `<REP GET fail>\n`; malformed/unknown frames receive
  `<unknown fail>\n`. Transport-level malformed frames receive `<fail>\n`. Person 3's client
  reports them as unsuccessful responses without caching metadata.
- Ranges use exclusive end offsets, matching the existing peer. Empty ranges
  are rejected except for an empty file. Only IPv4 endpoints are supported,
  matching the peer listener and the colon-separated assignment format.
- Filenames are safe whitespace-free basenames up to 249 bytes, leaving space
  for `.track`. Traversal, symlinks, non-regular metadata files, invalid ports,
  malformed numbers, invalid MD5 values, and out-of-file ranges are rejected.
- Metadata is limited to 512 KiB per file and replies to 1 MiB, consistent with
  Person 3's response cap. Corrupt/unreadable `.track` files cause LIST to fail
  rather than return a misleading count. Other filename extensions are ignored.
- Expiration is applied on UPDATE, as specified. LIST and GET do not rewrite
  stored timestamps or remove rows. No background expiration thread is included.
- The peer listing is an availability advertisement, not proof that a remote
  peer actually possesses the file. MD5 is used as required by the assignment.
- The store supports zero-byte files with `[0,0)` seed rows. The current Person 4
  downloader rejects zero-length peer rows, so automatic empty-file transfers
  require a downloader follow-up. Nonempty full transfers are covered below.

## Verified here

On November 11, 2026, the native macOS tracker built with warnings treated as
errors and passed all 12 handler tests, including the previously skipped TCP
test. Four networking test groups also passed. The full existing peer suite
passed with the external Mac semaphore adapter used during review; production
peer sources still target Linux.

`test-integration` passed with the real Person 1 server, Person 2 store, and
Person 3/4 peers: manual CREATE/UPDATE/LIST, verified metadata GET, two concurrent
full downloads with matching MD5 and completion updates, cache cleanup,
2,048-byte/CRLF framing, 32 competing TCP creates, 64 TCP updates with concurrent
GETs, peer expiry, and persistence across server restart. Slow GET readers no
longer block unrelated LIST/UPDATE because socket writes occur outside the
store lock. The same production-server integration tests passed with ASan/UBSan
and TSan instrumentation, without sanitizer diagnostics.

These are single-host loopback results, not two-machine evidence. A native
Linux run, physical two-machine demo, partial-download recovery, and the team's
progress-report update remain outstanding.
