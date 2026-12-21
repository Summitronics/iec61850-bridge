# iec61850d protocol 1.1.0

This document describes how a client talks to `iec61850d`. The machine-readable definition of every method, parameter, result and notification is [`iec61850d.openrpc.json`](iec61850d.openrpc.json) (OpenRPC 1.3, JSON Schema). Clients generate their models from it, and `tests/test_protocol_doc.py` keeps it in step with the daemon.

## Versioning

The protocol has its own [SemVer 2.0.0](https://semver.org/spec/v2.0.0.html) version, separate from the daemon's version:

- **MAJOR** goes up for any incompatible change: a removed or renamed method, parameter or field, a changed meaning, or a new required parameter.
- **MINOR** goes up for backwards-compatible additions: new methods, optional parameters, result fields or notifications. Clients must ignore result fields and notifications they don't know.
- **PATCH** goes up for corrections to this document or the schema that don't change any message.

The version changes in the same commit as the protocol change, and is recorded in the daemon's [changelog](../CHANGELOG.md). The daemon accepts any client whose MAJOR matches its own. A daemon release that raises the protocol MAJOR is itself a MAJOR release, or a MINOR one while the daemon is at 0.y.z.

## Transport

**Starting the daemon.** The client starts `iec61850d` as a child process:

```
iec61850d --socket PATH [--tmp-dir DIR] [--verbose|--quiet]
```

- `PATH` is a filesystem path, created with mode 0600, or `@name` for the Linux abstract namespace. On Android, use an app-private path or an abstract name with a random suffix.
- `--tmp-dir` is where `setFile` stages uploads. The default is `$TMPDIR` or `/tmp`; on Android, pass the app's cache directory.
- The client writes a one-time token as the first line on the daemon's stdin. The token is 16 to 256 characters; use at least 128 random bits.
- The client keeps stdin open. When stdin closes, because the client closed it or the client process died, the daemon releases every association and exits. This is the only lifetime mechanism, and unlike `PR_SET_PDEATHSIG` it works on Android regardless of which thread started the process.
- The daemon prints `READY` on stdout once the socket accepts connections. It logs to stderr, and on Android also to logcat under the tag `iec61850d`.
- `SIGTERM` and `SIGINT` shut the daemon down cleanly. Exit status 0 means a clean exit, 1 a startup failure such as a socket in use, 2 a usage error or a missing token.

**Connections.** At most 4 client connections may be open at once. Each connection must complete the handshake within 5 seconds.

**Framing.** Each message is a 4-byte big-endian length followed by that many bytes of UTF-8 JSON. A frame holds exactly one JSON-RPC 2.0 object; batches are not supported. The largest frame is 32 MiB. A larger length prefix gets a `-32004` error, after which the daemon closes the connection.

## Handshake

The first request on a connection must be `protocol.hello`:

```json
{"jsonrpc": "2.0", "id": 1, "method": "protocol.hello",
 "params": {"token": "3f9c…", "protocolVersion": "1.0.0", "client": "com.summitronics.iec61850/1.0.0"}}
```

```json
{"jsonrpc": "2.0", "id": 1, "result": {
  "protocolVersion": "1.0.0", "daemon": "iec61850d", "version": "0.1.0",
  "libraries": {"libiec61850": "1.6.3", "mbedtls": "3.6.8"},
  "features": ["model", "data", "dataSets", "reporting", "control", "settingGroups", "files", "tls", "network"]}}
```

A wrong token gives `-32001`, and a different major version gives `-32003`. Any other first request also gives `-32001`. In each of these cases the daemon closes the connection after sending the error.

## Associations

`associate` opens an MMS association to an IED and returns an `association` id, for example `"a3"`. Every IED-facing request then carries that id. Its rules:

- One connection may hold up to 16 associations, and the daemon serves them in parallel.
- Requests on the same association run one at a time, in the order they were sent.
- Responses to requests on different associations can arrive in any order, so match them by `id`.
- An association belongs to the connection that created it. Other connections cannot see or use it, and closing the connection releases it.
- An id becomes invalid after `release`, after `abort`, or after a `connectionLost` notification. Using it afterwards gives `-32002`.

On Android, `associate` takes an optional `network`, a handle from `Network.getNetworkHandle()`, and connects over that network rather than the default one; for example over a USB Ethernet adapter on the IED subnet while Wi-Fi carries the internet. The daemon lists the `network` feature in `protocol.hello` where it supports this, and elsewhere refuses the parameter with `-32602`. Added in protocol 1.1.0.

`listAssociations` returns the connection's associations and their states. `daemon.shutdown` stops the daemon.

## Methods

Method names follow the ACSI services of IEC 61850-7-2. The parameters and results of each method are in the OpenRPC document.

| Area | Methods |
| :--- | :--- |
| Daemon | `protocol.hello`, `listAssociations`, `daemon.shutdown` |
| Association | `associate` (TCP, TLS, ACSE password, AP titles), `release`, `abort` |
| Model | `getServerDirectory`, `getLogicalDeviceDirectory`, `getLogicalNodeDirectory`, `getDataDirectory`, `getDataDefinition` |
| Data | `getDataValues`, `setDataValues` |
| Data sets | `getDataSetDirectory`, `getDataSetValues`, `createDataSet`, `deleteDataSet` |
| Reporting | `getBRCBValues`, `setBRCBValues`, `getURCBValues`, `setURCBValues` |
| Control | `select`, `selectWithValue`, `operate`, `timeActivatedOperate`, `cancel` |
| Setting groups | `getSGCBValues`, `selectActiveSG`, `selectEditSG`, `getEditSGValue`, `setEditSGValue`, `confirmEditSGValues` |
| Files | `getFileDirectory`, `getFile`, `setFile`, `deleteFile` |

**References.** Object references use the ACSI form `LD/LN.DO.DA`, with the functional constraint (`fc`) as a separate parameter. Data sets are named `LD/LN.Name`, or `@Name` for a data set that exists only for this association. RCBs may be given as `LD/LN.Name`, and the daemon inserts `.BR.` or `.RP.` according to the method. The MMS forms (`LD/LN$FC$...`) never appear in results.

**Multi-item reads and writes.** `getDataValues`, `setDataValues`, `getEditSGValue` and `setEditSGValue` take an `items` array and return a `results` array of the same length. Each result is `{"value": …}` for a read, `{}` for a write, or `{"error": …}` when that item failed. The request as a whole fails only when it is malformed or the association is unusable.

**Reporting.** `setBRCBValues` and `setURCBValues` write only the attributes that are given, all in one SetRCBValues request, and return the RCB as read back afterwards. When `rptEna` becomes true, the report handler is installed before the write, so no report is missed. Reports then arrive as `report` notifications.

**Control.** `ctlVal` is a [value](#values), and `originator` defaults to `{"orCat": 3, "orIdent": "iec61850d"}`. A successful response includes the object's `controlModel`. For enhanced-security models, the final outcome arrives later as a `commandTermination` notification. A failed control carries `lastApplError` and `controlModel` in `error.data`.

**Files.** `getFile` returns the file content as base64 and refuses files larger than `maxSize`: 8 MiB by default, 16 MiB at most. `setFile` takes base64 content. MMS uploads are pulled by the IED (ObtainFile), so the daemon briefly stages the content in `--tmp-dir`.

## Notifications

Notifications are JSON-RPC requests without an `id`, sent from the daemon to the client that owns the association.

| Method | When |
| :--- | :--- |
| `report` | An enabled RCB sent a report. It lists only the members that were included, with their `index` in the data set, and `reference`, `fc` and `reasons` when the RCB's `optFlds` request them. |
| `commandTermination` | An enhanced-security control finished. `success` is false when the IED reported an error, and `lastApplError` then gives the details. |
| `connectionLost` | The IED connection dropped without `release` or `abort`. The association id is already invalid. |
| `goose` | Reserved. GOOSE needs raw Ethernet access, which an unrooted Android device does not grant, so 1.0 does not offer it. A daemon that supports it lists `goose` in `features`. |

## Values

An MMS value is an object `{"type": …, "value": …}`:

| `type` | `value` |
| :--- | :--- |
| `boolean` | `true` / `false` |
| `int`, `uint` | JSON integer (64-bit range) |
| `float` | JSON number, or `"NaN"`, `"Infinity"`, `"-Infinity"`; optional `"bits": 32` (default) or `64` when writing |
| `bitString` | string of `0`/`1`, first bit first, e.g. quality `"0000000000000"` |
| `octetString` | lowercase hex |
| `visibleString`, `unicodeString` | string |
| `utcTime` | `"2026-01-31T12:00:00.000Z"`, plus `"quality": {"leapSecondsKnown", "clockFailure", "clockNotSynchronized", "timeAccuracy"}` |
| `binaryTime` | same time format |
| `structure`, `array` | array of values |
| `error` | MMS data access error name, e.g. `"object-non-existent"` (read results only) |

`getDataDefinition` returns the type tree in a matching form. Each node has a `type`; components have a `name`; integers and floats have `bits`; strings have `size` and `variable`; arrays have `size` and `element`.

## Errors

Errors are JSON-RPC error objects `{"code", "message", "data"?}`.

| Code | Meaning |
| :--- | :--- |
| -32700, -32600, -32601, -32602, -32603 | JSON-RPC: parse error, invalid request, unknown method, invalid params, internal error |
| -32001 | unauthorized (bad token, or a request before `protocol.hello`) |
| -32002 | unknown association |
| -32003 | protocol version mismatch |
| -32004 | limit exceeded (frame size, clients, associations, file size) |
| 1 – 12 | IEC 61850-7-2 ServiceError: 1 instance-not-available, 2 instance-in-use, 3 access-violation, 4 access-not-allowed-in-current-state, 5 parameter-value-inappropriate, 6 parameter-value-inconsistent, 7 class-not-supported, 8 instance-locked-by-other-client, 9 control-must-be-selected, 10 type-conflict, 11 failed-due-to-communications-constraint, 12 failed-due-to-server-constraint |
| 100 | not connected |
| 101 | connection lost |
| 102 | connection rejected (refused, TLS failure, authentication failure) |
| 103 | timeout |
| 104 | service not supported by the IED |
| 199 | unknown |

For codes 1 and above, `data.serviceError` holds the name and `data.detail` holds the more specific libIEC61850 or MMS cause, for example `"object-access-denied"`.
