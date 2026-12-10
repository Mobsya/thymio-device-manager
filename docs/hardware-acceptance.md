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
