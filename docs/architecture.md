# Architecture

How `iec61850d` is put together, for anyone changing it. What it does for clients is in the [protocol specification](../protocol/README.md); how to build it is in [building](building.md).

## Process and lifetime

`iec61850d` is one process with one listening Unix socket: a path, or `@name` in the abstract namespace, which is what the Android app uses.

```mermaid
sequenceDiagram
    participant Parent as Parent (the app)
    participant D as iec61850d
    participant IED
    Parent->>D: start, token on stdin (first line)
    D-->>Parent: READY on stdout
    Parent->>D: connect to socket, protocol.hello(token)
    Parent->>D: associate(host, port, ...)
    D->>IED: MMS association (TCP 102, optionally TLS)
    Parent->>D: getDataValues, setDataValues, operate, ...
    D-->>Parent: report, commandTermination, connectionLost (notifications)
    Parent--xD: stdin closes
    D->>IED: release associations, exit
```

- **Token.** The first line on stdin is a one-time token. Every client must present it in `protocol.hello` within a few seconds of connecting, or it is disconnected. The comparison is constant-time.
- **Lifeline.** The daemon keeps reading stdin after the token and exits when it closes, so it never outlives its parent, even if the parent is killed.
- **Limits.** At most `MAX_CLIENTS` (4) clients, `MAX_ASSOCIATIONS_PER_CLIENT` (16) associations each, and `MAX_FRAME_SIZE` (32 MiB) per frame, all in [`src/daemon.h`](../src/daemon.h). Exceeding one returns `-32004`.

## Threads

| Thread | Runs | Owns |
| :--- | :--- | :--- |
| Main | `server_run` in [`server.c`](../src/server.c): one `poll` loop over the listening socket, every client socket, stdin and a wake-up pipe | Clients, their association lists, framing and JSON-RPC dispatch |
| One worker per association | `worker` in [`assoc.c`](../src/assoc.c): takes jobs from the association's queue, one at a time, and calls the service | The association's `IedConnection`, its control objects and report subscriptions |
| libIEC61850's own threads | Connection handling and report callbacks | Nothing of ours; callbacks only format a notification and send it |

Requests on one association run in order; different associations run in parallel, so one slow IED never blocks another. The main thread answers `protocol.hello` and `listAssociations` itself; `associate` starts a new association and runs on its worker.

Sending is the only thing every thread does: `client_send` writes whole frames under the client's write lock, so responses and notifications never interleave.

When an association ends (released, aborted or lost), its worker posts it to a dead queue and wakes the main loop through the pipe; the main thread then joins the worker and frees it. Nothing is freed on the thread that is still using it.

## Source files

| File | Contents |
| :--- | :--- |
| [`main.c`](../src/main.c) | Command line, reading the token, signals, starting the server |
| [`server.c`](../src/server.c) | Socket, framing (4-byte big-endian length prefix), the handshake, dispatch to associations, notifications, the dead queue |
| [`assoc.c`](../src/assoc.c) | Associations: start, job queue, worker thread, teardown |
| [`services.c`](../src/services.c) | The ACSI services, one function per protocol method, found by `service_find` |
| [`values.c`](../src/values.c) | `MmsValue` and type specifications to and from JSON |
| [`util.c`](../src/util.c) | Logging, encodings, time formats, parameter parsing, error mapping (`rpc_set_ied_error` turns libIEC61850 errors into protocol codes) |
| [`demo/demo_ied.c`](../src/demo/demo_ied.c) | The demo IED: a libIEC61850 server for [`demo/substation.cfg`](../demo/substation.cfg) with simulated process values, controls and protection |

## Adding a protocol method

1. Specify it in [`protocol/README.md`](../protocol/README.md) and [`iec61850d.openrpc.json`](../protocol/iec61850d.openrpc.json), and bump the protocol version by its [rules](../protocol/README.md#versioning). `tests/test_protocol_doc.py` checks that the two agree.
2. Implement it in `services.c` as a `service_fn` and add it to the method table. Services run on the association's worker thread and may block on the IED.
3. Map failures with `rpc_set_ied_error` so clients get the documented codes.
4. Add an integration test in `tests/` against the simulator or the demo IED.
5. Add a line under `[Unreleased]` in the [changelog](../CHANGELOG.md).

## Security model

The socket is local, and on Android it lives in the abstract namespace, where any app on the device could connect. The token is what keeps other apps out: it never touches the filesystem or the command line, and only the parent knows it. Everything the daemon does on the network is on behalf of an authenticated client. The daemon stores nothing: no passwords, certificates or settings outlive the process, apart from temporary files for file transfers in `--tmp-dir`.
