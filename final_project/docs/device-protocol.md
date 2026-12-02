# Device protocol version 1

Scope: first milestone only, touch events and display state. All examples are proposed project messages implemented by the backend, not M5Stack factory firmware APIs.

Connect to `ws://PI_ADDRESS:8000/device` with `Authorization: Bearer YOUR_TOKEN` in the WebSocket upgrade headers. On shared networks use TLS and `wss://` after configuring it. Keep the token out of URLs and source control.

Within 10 seconds of connecting, send:

```json
{"type":"hello","protocol":1,"device_id":"stackchan-01"}
```

The server replies:

```json
{"type":"hello_ack","protocol":1,"device_id":"stackchan-01"}
```

Device IDs contain 1–64 letters, digits, underscores, or hyphens. An already-connected ID is rejected; reconnect after the old connection closes. Reconnect with exponential backoff capped at 10 seconds. Do not replay old button presses after reconnecting.

For touch press and release:

```json
{"type":"event","name":"ptt_pressed"}
{"type":"event","name":"ptt_released"}
```

For this milestone, the backend answers with `listening` on press and `idle` on release. These are display changes only; recording will be added later.

```json
{"type":"command","command_id":"unique-id","name":"set_face","args":{"state":"listening"}}
```

Allowed face states: `idle`, `listening`, `thinking`, `speaking`, `error`. Apply the command, then return its ID:

```json
{"type":"ack","command_id":"unique-id","status":"ok"}
```

If applying the command fails:

```json
{"type":"ack","command_id":"unique-id","status":"error","detail":"Display unavailable"}
```

Send an application heartbeat every 20 seconds; the server closes idle sessions after 60 seconds without a message:

```json
{"type":"event","name":"heartbeat"}
```

Response:

```json
{"type":"heartbeat_ack"}
```

Unknown messages, invalid fields, and acknowledgments for unknown command IDs close the connection with code 1008. All messages are JSON objects. The firmware accepts server JSON frames up to 511 bytes and acknowledges each command after applying it. It reassembles transport chunks within a frame; RFC continuation frames are not supported in this small-message milestone. The server caps unacknowledged commands at 32, then requires reconnecting. This milestone has no automatic command retries or command persistence. The pairing helper preserves the token across backend restarts.

Real-device setup: [pair and test](device-link.md).
