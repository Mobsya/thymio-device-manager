# Hardware acceptance

Automated CI uses no robot. Before declaring a hardware release verified, record
the OS, architecture, robot firmware, dongle firmware, executable version and
results for each platform below. Do not infer hardware success from compilation.

| Platform | USB discovery | Dongle discovery | Reconnection | Compile/run | Firmware update |
| --- | --- | --- | --- | --- | --- |
| Ubuntu 26.04 x64 | Pending | Pending | Pending | Pending | Pending |
| macOS Intel | Pending | Pending | Pending | Pending | Pending |
| macOS Apple Silicon | Pending | Pending | Pending | Pending | Pending |
| Windows 10/11 x64 | Pending | Pending | Pending | Pending | Pending |

1. Run the extracted release archive with platform prerequisites installed.
2. Connect a Thymio through USB and verify an existing TDM client discovers it.
3. Compile a short Aseba program, run it, stop it, and read a robot variable.
4. Disconnect/reconnect USB and confirm the device becomes available again.
5. Repeat through a wireless dongle, including multiple already-paired robots.
6. On a designated test robot, exercise the client's normal firmware-update flow
   and verify the version and reconnection afterwards.
7. Stop/restart the manager, and verify a second simultaneous instance is rejected.

Also run on the oldest supported OS versions where available; hosted CI runner
versions are newer than some of the deployment targets.

## Native Linux wired USB acceptance, 2026-12-10

**Failed on repeated USB reconnection.** Commit `061a8f1` (TDM 1.0.0,
upstream libusb 1.0.30) ran on Manjaro x86-64, kernel `7.3.4-3-MANJARO`.
The built executable matched the one in the release archive. Its SHA-256 was
`66357bf16ed9cc8e2528ad9d1c0fed7a9404ddebb6e791b185df026d4f8acc85`.
The desktop user ran the manager with Avahi active. The wired Thymio II
(`0617:000a`) reported firmware 14, name `hippo-480`, and node ID
`c71f69fd-e506-4448-a980-2a203f7427b0`. The client was tdmclient 0.1.21 over
localhost TCP. All 10 CTest tests passed, including both Linux USB regressions.

| Hardware check | Result |
| --- | --- |
| Robot attached at manager startup | One available node in 1.68 s. |
| Live reads | Three hand passes produced front-center proximity peaks of 5436, 5450 and 5448, each returning to zero. |
| RAM program | Compile, run, stop and unlock succeeded. The operator saw the top LED blink, and its green-channel readback alternated between 0 and 24. |
| First plug after starting empty | The client initially listed zero nodes. The robot was available in 1.52 s, with a fresh proximity reading in 1.65 s. |
| Repeated reconnection during a sensor watch | Four completed reconnects returned the same available node. The manager aborted on the next removal. |
| Clean shutdown and restart with USB attached | Both instances exited with status 0. After restart the robot was available in 1.69 s, returned sensor data, and ran and stopped the LED program. |

Times below are measured from the host observing USB attachment. The
acceptance deadline was 10 s. A brief additional contact ended while the
device was opening. The manager recovered at the next sustained attachment,
counted as cycle 4.

| Reconnect | `061a8f1` available (s) | `061a8f1` fresh reading (s) | Parent available (s) | Parent fresh reading (s) |
| --- | ---: | ---: | ---: | ---: |
| 1 | 1.20 | 1.33 | 0.91 | 1.04 |
| 2 | 1.66 | 1.78 | 0.91 | 1.04 |
| 3 | 0.90 | 1.03 | 0.70 | 0.83 |
| 4 | 0.87 | 1.00 | 1.49 | 1.62 |
| 5 | Manager aborted | — | 1.28 | 1.41 |

On the final removal at 17:02:06 CET the manager (PID 24291) logged
`free(): invalid pointer` and exited with `SIGABRT`. The core dump showed the
USB write-completion callback on the libusb event thread. After reattachment,
`lsusb` listed the robot on bus 005
as device 011. Neither TDM port had a listener, and the client received
`ECONNREFUSED` before the manager was restarted.

The parent commit `2a9429a`, built separately with its original Mobsya libusb,
completed five ordinary cable cycles on the same robot, cable, port, and
client. A single manager process served fresh readings after every reconnect,
ran and stopped the RAM program after cycle 5, and exited cleanly. Only the
migrated build aborted during this comparison.

### Retest with the USB buffer ownership fix

**Passed on the same wired Thymio II.** The failed write callback attempted
to erase the caller's buffer from the manager's read-buffer pool. The patched
Release build based on `061a8f1` restricts that cleanup to reads and uses the
same libusb 1.0.30. The executable's SHA-256 was
`0af6f46d28d31d818c0de0416a2cde373f98ef99321bbe6a67d51d5b314940f4`.
All 11 Release CTest tests passed. The new `usb-transfer-errors` test also
passed under AddressSanitizer with leak detection enabled.

During a live proximity watch, each unplug removed the node and each replug
returned one available robot with the original node ID. The same manager
process (PID 29992) served all five cycles. Times are measured from host USB
attachment.

| Reconnect | Node available (s) | First fresh proximity reading (s) |
| --- | ---: | ---: |
| 1 | 0.95 | 1.08 |
| 2 | 0.83 | 0.95 |
| 3 | 0.95 | 1.07 |
| 4 | 1.20 | 1.33 |
| 5 (quick replug, 1.74 s unplugged) | 0.83 | 0.95 |

After cycle 5, the RAM LED program ran, its green-channel readback alternated
between 0 and 24, and the robot acknowledged stop and unlock. After a clean
manager restart with the cable attached, the client received a fresh sensor
reading in 1.82 s and repeated the LED run and stop. Both manager processes
exited with status 0.
