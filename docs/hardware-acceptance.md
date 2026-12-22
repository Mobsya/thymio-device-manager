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

## Native Linux wireless dongle acceptance, 2026-12-14

**Failed wireless discovery on this setup.** On all five attempts with
`f4699a4` and libusb 1.0.30, TDM reported a connected `Thymio2Wireless` node,
then logged `Error while reading aseba message overflow` and closed the USB
endpoint before the robot became available. The pre-migration build
(`2a9429a`, Mobsya libusb `eef5d10`) reproduced the failure on both USB
ports. A separately packaged TDM 1.0.0 from the Linux launcher also reproduced
it. These comparisons establish that the failure predates the libusb upgrade.
Its cause remains open.

The host ran Manjaro x86-64, kernel `7.3.4-3-MANJARO`, with one powered
Thymio II and one Mobsya wireless dongle (`0617:000c`). TDM ran as the
desktop user. The client used tdmclient 0.1.21 on localhost TCP and an
independent WebSocket connection on the second port. The native Aseba node ID
was 31263. Discovery ended before TDM obtained the robot firmware or a stable
UUID. The dongle reported USB device revision `0000`. Its firmware version
was unavailable.

All 11 Release CTest tests passed, including the three USB regression tests.
The freshly packaged and extracted executable matched the tested build at
SHA-256 `69823094b7a1a279df11013a8b7a9a93c789a59fd7ef919cdd28abaad162e9ba`.

The table measures elapsed time between the TCP client's first `connected`
notification and its `disconnected` notification. Every row ended before
`available`.

| Build | USB port | Discovery condition | Connected to disconnected |
| --- | --- | --- | ---: |
| `f4699a4` | `5-4` | Robot on, dongle present at startup | 2.01 s |
| `f4699a4` | `5-4` | Manager restarted with dongle attached | 2.06 s |
| `f4699a4` | `5-4` | Manager started empty, then dongle inserted | 2.23 s |
| `f4699a4` | `5-4` | Dongle stayed attached, robot powered on after manager startup | 2.24 s |
| `2a9429a` | `5-4` | Robot on, dongle present at startup | 2.23 s |
| `f4699a4` | `1-5` | Robot on, dongle present at startup | 4.18 s |
| `2a9429a` | `1-5` | Same hardware and startup sequence | 3.50 s |
| Launcher TDM 1.0.0 | `1-5` | Same hardware and startup sequence | 3.88 s |

On the empty-start test, Linux logged two descriptor-read errors (`-71`)
before enumerating the dongle. From successful USB attachment, the TCP client
saw the node at 1.07 s and lost it at 3.29 s. On the second port, TCP and
WebSocket observed the same node and disconnect. Both source builds recorded
a bulk transfer completion with kernel status `-75` (`EOVERFLOW`) and zero
bytes transferred.

The current build rejected a simultaneous second manager with status 114.
All test managers stayed alive after the endpoint closed and exited with
status 0 on shutdown. Live proximity readings, RAM program execution, and
the six reconnects during a sensor watch remain unverified because none of
the runs produced an available robot. No program, flash, or pairing writes
were issued.

### Wireless discovery diagnosis and retest

A read-only USB cable capture from this robot identified firmware 14, Aseba
protocol 9 and persistent UUID `c71f69fd-e506-4448-a980-2a203f7427b0`.
The VM description comprised a header and 121 fragments for 44 variables,
17 local events and 60 native functions. Fragment 63 was a 65-byte reply
describing `_system.settings.write`. Only its description was requested.

Over the dongle, Linux reported a bulk IN overflow even with a packet-aligned
3,200-byte buffer. Initializing CDC to 115200 8N1 alone reproduced the same
failure. The kernel CDC ACM path delivered fragment 63 on one run, then lost
the start of a later reply. A libusb diagnostic retrieved all 122 frames by
reopening the dongle and checking the robot's UUID after each interruption.
All frames matched the independent wired capture byte for byte. This run
required 44 reopens. A separate direct radio test received 150 consecutive
seven-channel proximity samples. Their peak ranged from 0 to 5,390 and both
motor targets read zero.

The first manager build with identity-checked recovery reported the original
UUID and firmware over both TCP and WebSocket. Its VM variable sizes, event
names and native argument sizes matched the wired reference. It compiled and
ran the RAM LED program, reported the green channel alternating between 0 and
24, and acknowledged stop and unlock. The first physical reconnect exposed a
race with the desktop USB access rule. A subsequent run reproduced an
incomplete discovery reply that stalled the stream on reinsertion.

In a targeted test of fragment 114, a 3,200-byte bulk read twice returned
`LIBUSB_ERROR_TIMEOUT` with all 64 bytes of the reply present. A 64-byte
read twice returned success with the identical reply. The Linux manager now
reads one USB packet at a time during single-node wireless discovery and
retains valid bytes reported on timeout. A read deadline also covers split
replies. After an overflow, the manager discards untrusted input, checks a
fresh identity reply, and retries only the outstanding description fragment.
If clearing the input endpoint cannot recover it, the manager can reopen the
dongle and check the previously read UUID. Discovery uses no saved description.

The packaged Linux x64 executable had SHA-256
`5b59e23922f903639bf716a81d6802bc5b1f86a2e5a75cf3365d53a3964e9f3d`.
With only the dongle attached, its first fresh seven-channel proximity sample
arrived 19.79 s after launch. The watch registered hand movement above 5,300.
TCP and WebSocket reported the same persistent UUID. All 44 variable sizes,
17 event names and 60 native function signatures exposed by the client matched
the wired reference. The packaged manager acknowledged lock, RAM compilation,
run, stop and unlock, and the client observed the green channel alternate
between 0 and 24.

One manager process (PID 39017) also handled a robot-only power cycle with the
dongle continuously attached. Clients reported the robot offline, then received
fresh readings under its original UUID. In that same process the direct cable
path independently returned the same UUID, VM signatures and a fresh proximity
reading. The cable served only as a reference and a separate transport test.

The same process saw seven physical dongle reattachments. Six yielded fresh
proximity data. On the other attempt the USB device disappeared during
fragment 76, before discovery completed. The manager stayed alive, and the
next attachment recovered. Times below start at successful host enumeration.

| Attachment | USB port | Node available (s) | First fresh proximity sample (s) |
| --- | --- | ---: | ---: |
| Ordinary replug | `5-4` | 23.53 | 23.76 |
| Disconnected again during discovery | `5-4` | — | — |
| After 30.11 s disconnected | `5-4` | 25.57 | 25.83 |
| Quick replug, 2.16 s disconnected | `5-4` | 19.21 | 19.49 |
| After 7.12 s disconnected | `5-4` | 9.39 | 9.62 |
| Return from the cable comparison | `5-4` | 24.14 | 24.41 |
| Move to the second port | `1-5` | 9.49 | 9.80 |

The second port also returned the expected VM signatures. The manager rejected
a simultaneous second instance with exit status 114 and exited with status 0
at the end of this run. The host still reported USB bulk IN overflows during
discovery, so the number of retries and the discovery time varied.

After restarting the packaged manager with the dongle still on port `1-5`,
the first fresh proximity sample arrived in 9.26 s. A second client
independently observed the RAM program toggle the green channel, both motor
targets at zero, and a final VM state of `Stopped` with `NoError`. Stop and
unlock were acknowledged, and the restarted manager exited with status 0.
Flash, firmware and pairing settings were preserved.

All 13 Linux Release CTest tests passed. The USB transfer, wireless discovery,
hotplug-access and enumeration tests also passed with AddressSanitizer and
leak detection. The hardware coverage was one paired Thymio II and one dongle
on two host ports.

## Boost 1.93.0 wireless retest on Linux, 2026-12-21

The packaged TDM 1.0.0 passed with one Thymio II running firmware 14 and one
wireless dongle (`0617:000c`) on Manjaro x86-64, kernel `7.3.9-1-MANJARO`.
The dongle reported USB revision `0000`. Its firmware version was unavailable.
The executable's SHA-256 was
`0385c9c8611857efed2e769c7204ee539825a080269d319f8024a7a2ab5bba5d`.

TCP and WebSocket clients using tdmclient 0.1.21 reported the same robot UUID
and VM description (44 variables, 17 events and 60 native functions). Both
observed three green flashes from a RAM-only Aseba program. The manager
acknowledged stop and unlock. Both motor targets read zero throughout the test.

After a manager restart, both clients detected hand movement and a physical
dongle removal. The same process rediscovered the original UUID 22.24 s after
USB reattachment and delivered fresh proximity readings at 22.55 s. New clients
confirmed the VM was stopped without errors. Both manager runs exited cleanly.
The test left flash, firmware and pairing unchanged.

## FlatBuffers 26.12.11 wired USB retest on Intel macOS, 2026-12-22

The packaged TDM 1.0.0 passed on macOS 26.7.3 x86-64 with one wired Thymio II
running firmware 14. The executable's SHA-256 was
`3dcba183b42b37809705e5d7c516cff5f0d4fc9b10319b8add3ed0c26938bbdf`.

With both FlatBuffers 25.12.19 and 26.12.11, TCP and WebSocket clients using
tdmclient 0.1.21 negotiated protocol 1, found the same robot and read seven
horizontal proximity values. Both clients reported 44 variables, 17 events
and 60 native functions.

To check handshake ordering, both clients connected before USB discovery
and waited 1.4 seconds before sending the protocol 1 handshake. Both daemon
versions stalled before the fix. With node notifications deferred until
handshake completion, both transports returned the handshake and node list
in order. Ten consecutive daemon smoke tests passed with the robot attached.

On 26.12.11, the TCP client loaded and ran a RAM-only Aseba program. It sent
`fb_in` with `[-12, 34]` and both clients received the matching `fb_out`
event. Both observed the top LED's green channel change from 0 to 16 and
back to 0. Both motor targets stayed at zero. The client stopped the program
and unlocked the robot. Both clients confirmed a stopped VM without errors.

## Windows DNS-SD acceptance

Record the Windows edition/build, hostname, network interfaces, client version
and result for each run. Use a fresh Windows 10 x64 installation and Windows 11.
Extract the candidate ZIP and run it as a standard user.

1. On a system without Bonjour, test both discovery directions with the independent
   peer. Install `zeroconf==0.148.0` in a Python test environment and run
   `python tests/discovery_interop.py <extracted-tdm> <protocol-probe>` from the
   matching checkout on a multicast-capable network. This exercises a simulator
   advertised before startup and again while TDM is running.
2. Browse from another machine with `dns-sd -B _mobsya._tcp local.` on macOS and
   `avahi-browse -rt _mobsya._tcp` on Linux. Resolve the manager instance and
   compare its TCP port, TXT UUID and WebSocket port to the protocol handshakes.
   Try an existing client on both transports. Remote sessions should be refused
   by default and succeed on the same LAN with `--allow-remote-connections`.
3. Start and restart a real simulator. Check its name and type, exchange data,
   and confirm that it appears once and disappears when disconnected. Repeat
   with a legacy Bonjour client or simulator installed on Windows.
4. Watch from a second machine through refresh, sleep/wake, switching between
   Wi-Fi and Ethernet, and TDM stop/restart. Check IPv4 and dual-stack networks,
   one resolvable instance per manager and removal of obsolete endpoints.
5. On a network that blocks multicast, connect directly to localhost and read a
   variable from a wired robot and from a wireless-dongle robot. Record any
   missing-native-API warning on older Windows installations.
