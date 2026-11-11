# Person 2: tracker commands and metadata

This module implements `createtracker`, `updatetracker`, `REQ LIST`, and
`GET filename.track` in C with POSIX threads and files. It builds as
`libtracker.a`. It does not implement the tracker listener, configuration
loader, or worker lifecycle; those are Person 1's responsibilities. The current
repository has no production tracker server to attach it to yet.

## Build and test

```sh
make -C tracker
make -C tracker test
```

`make` and `make test` at the repository root also include this module and the
existing Person 3 peer. The complete peer targets Linux. The Person 2 module
and its tests also build on macOS.

When the environment prohibits binding listening sockets, run:

```sh
make -C tracker test-unit
```

This explicitly skips only the TCP test. It still runs the C handler/storage
tests and exercises Person 3's unchanged `tracker_client.c` over local socket
pairs, including LIST parsing, GET framing, MD5 verification, and atomic cache
creation. The full suite adds a loopback TCP fixture and the same peer client.
Both network adapters are tests, not the team's production tracker server.

## Person 1 integration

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
archive from the existing shared utility implementation. The worker must set
socket timeouts and the server should ignore `SIGPIPE`, as Person 3's peer does.
The dispatcher never reads from, sends to, or closes sockets. Receive TCP frames
in a loop, not with a single `read`, and enforce `TRACKER_REQUEST_LIMIT` (2,048
bytes). Each connection carries one command and must close after the reply.

If Person 1 already dispatches commands, call `handleCreateTracker`,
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
  `<unknown fail>\n`. Confirm these extensions with Person 1. Person 3's client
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

## Verified here

On November 11, 2026, the module built on macOS with warnings treated as errors.
`make -C tracker test-unit` passed 11 tests; the TCP-only test was explicitly
skipped. Coverage includes all four named handlers, persistence, metadata GET
checksums, sorted/repeated LIST, optional descriptions, empty files, expiry,
multi-range refresh, malformed requests, corrupt metadata, symlink/FIFO
rejection, failed writes, 32 competing creates, and 64 concurrent updates with
interleaved reads. The existing peer client verified and cached metadata over
local socket pairs.

The full TCP test was attempted but the environment rejected listener binding
with `Operation not permitted`. Testing against Person 1's production server,
Linux runtime execution, and the two-machine demo remain unverified. This work
does not establish a complete file transfer or update the team's progress report.
