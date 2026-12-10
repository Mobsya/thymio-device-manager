# Runtime and compatibility

The standalone executable preserves TDM protocol version 1, the original
FlatBuffers schema, discovery identifiers, single-instance lock and command-line
behavior. No public C++ SDK is installed. Client applications can continue using
their existing TDM bindings. Both TCP and WebSocket verify each incoming message,
including embedded FlexBuffers. An invalid message or one larger than 102,400
bytes closes that client's connection. The limit covers the complete serialized
message, including all WebSocket fragments.

TDM checks for firmware and downloads images asynchronously from `https://www.thymio.org`.
Both requests verify the server hostname and certificate chain. Linux uses the distribution
CA certificates in `/etc/ssl/certs` (the `ca-certificates` package on Ubuntu). macOS and
Windows use their system trust policies. If a download fails, check the daemon log,
the system clock, and the trust settings for any TLS-inspecting proxy. The robot stays
connected on a download failure and the client can retry.

Native Linux packages link libusb 1.0.30 statically and use kernel netlink events
to track USB devices. The packaged udev rule grants device access. In Flatpak
or other user namespaces that remap the kernel sender UID to 65534, upstream
libusb drops those events. A robot present at startup may be visible while
later connections and reconnections go undetected.

Linux uses Aware with Avahi and requires the Avahi and D-Bus services for
discovery. On macOS, Aware uses system Bonjour. On Windows, TDM uses the
native DNS-SD functions in the system `dnsapi.dll`. The manager publishes
`_mobsya._tcp.local.` and browses `_aseba._tcp.local.` for simulated devices.
The advertisement carries the manager UUID and WebSocket port.

On older Windows builds with missing DNS-SD functions, TDM logs the limitation.
If network policy blocks multicast, automatic discovery may also be unavailable.
Connect directly to localhost over TCP (8596) or WebSocket (8597) to use a USB
robot or wireless dongle. The remote-access flag still controls connections from
other machines. Legacy clients and simulators may have their own Bonjour dependency.

The initial archives are unsigned by a trusted publisher. Apple notarization,
Windows Authenticode, native installers, background-service setup, Linux ARM,
Windows ARM and Windows x86 are outside this first release.

The inherited device-manager reference is retained for feature documentation.
Some launcher-specific instructions there describe Thymio Suite rather than this
standalone package; use this project's README for launching and installing it.
