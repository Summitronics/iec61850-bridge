# iec61850d protocol (draft 0.1)

Status: **draft**. Nothing implements this yet; it will change as the daemon is written. The JSON Schema for every message will live next to this file and is the source the app generates its models from.

## Transport

- **Socket:** a Unix domain socket. The client passes the socket path as the first argument when it starts `iec61850d`. On Android this is an abstract-namespace or app-private path.
- **Authentication:** the client also passes a one-time token (argument or stdin). The first request on a connection must present it; anything else closes the connection.
- **Lifetime:** the daemon exits when its parent process dies or when the last client disconnects after a shutdown request.
- **Framing:** each message is a 4-byte big-endian length followed by that many bytes of UTF-8 JSON. One JSON-RPC object per frame; batches are not used.

## Messages

[JSON-RPC 2.0](https://www.jsonrpc.org/specification): requests carry an `id`, notifications from the daemon do not.

### Handshake

The first call is `protocol.hello`:

```json
{"jsonrpc": "2.0", "id": 1, "method": "protocol.hello",
 "params": {"token": "<one-time token>", "protocolVersion": "0.1", "client": "com.summitronics.iec61850/1.0.0"}}
```

The reply carries the daemon's `protocolVersion` and its supported feature list. A major-version mismatch is an error and the client stops.

### Requests

Method names follow the ACSI services of IEC 61850-7-2, not libIEC61850's C API. Every request after `associate` carries the `association` handle it returned, so one daemon can serve several IEDs at once.

| Area | Methods |
| :--- | :--- |
| Association | `associate`, `release`, `abort` |
| Model | `getServerDirectory`, `getLogicalDeviceDirectory`, `getLogicalNodeDirectory`, `getDataDirectory`, `getDataDefinition` |
| Data | `getDataValues`, `setDataValues` |
| Data sets | `getDataSetValues`, `setDataSetValues`, `createDataSet`, `deleteDataSet`, `getDataSetDirectory` |
| Reporting | `getBRCBValues`, `setBRCBValues`, `getURCBValues`, `setURCBValues` |
| Control | `select`, `selectWithValue`, `operate`, `cancel`, `timeActivatedOperate` |
| Setting groups | `selectActiveSG`, `selectEditSG`, `setEditSGValue`, `confirmEditSGValues`, `getSGCBValues` |
| Files | `getFileDirectory`, `getFile`, `setFile`, `deleteFile` |
| GOOSE | `goose.subscribe`, `goose.unsubscribe` (live capture needs the daemon started through `su` on a rooted device) |

### Notifications (daemon to client)

| Method | When |
| :--- | :--- |
| `report` | A subscribed report control block delivers a report |
| `commandTermination` | An enhanced-security control finishes |
| `goose` | A subscribed GOOSE message arrives |
| `connectionLost` | An association drops |

### Errors

Errors use JSON-RPC error objects. Codes from -32768 to -32000 keep their JSON-RPC meaning. ACSI service errors use positive codes that map one-to-one to the `ServiceError` values in IEC 61850-7-2, with the textual name in `error.data.serviceError`.
