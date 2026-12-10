These TDM v1 messages were encoded with Mobsya FlatBuffers commit
`daa69a0cdd2069aa05c4e5cbf8b85b8fbd2a9b42` using the repository's
`thymio.fbs` and `flatc -b`. Each file contains the message body before
transport framing. Keep the bytes from the legacy encoder for compatibility tests.

| File | Message | Contents |
| --- | --- | --- |
| `handshake.bin` | ConnectionHandshake | Schema defaults |
| `variables.bin` | SetVariables | Request 41, variable `motor` with value `[-12, 34]` |
| `events.bin` | SendEvents | Request 42, event `tick` with value `7` |
