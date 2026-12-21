"""Check a TDM executable against an independent DNS-SD peer on a multicast-capable host.

Linux requires avahi-browse (avahi-utils on Ubuntu) to observe service withdrawal.
"""
import argparse
import re
import select
import sys
import threading
import time
from contextlib import contextmanager
import os
from pathlib import Path
import signal
import socket
import subprocess
import tempfile
import uuid
import zlib



def local_address():
    # Let the OS select the default multicast interface.
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.connect(('224.0.0.251', 5353))
        return sock.getsockname()[0]


@contextmanager
def running(binary):
    options = {'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP} if os.name == 'nt' else {}
    with tempfile.TemporaryFile() as log:
        process = subprocess.Popen([binary], stdout=log, stderr=subprocess.STDOUT, **options)
        try:
            yield
            assert process.poll() is None, 'TDM exited early'
            process.send_signal(signal.CTRL_BREAK_EVENT if os.name == 'nt' else signal.SIGTERM)
            process.wait(timeout=10)
        except BaseException:
            log.seek(0)
            lines = log.read().decode(errors='replace').splitlines()
            print('\n'.join(line for line in lines if 'Server Password:' not in line), flush=True)
            raise
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()


def check_handshakes(probe, address, port, ws_port, manager_id):
    assert (port, ws_port) == (8596, 8597)
    for transport, endpoint in [('tcp', port), ('websocket', ws_port)]:
        response = subprocess.check_output([probe, transport, str(endpoint), '--discover', address],
                                           text=True, timeout=10)
        assert response.split() == [str(uuid.UUID(manager_id)), str(ws_port)], response


def expected_instance_name():
    hostname = socket.gethostname().encode()
    name = b'Thymio Device Manager on ' + hostname
    if len(name) <= 63:
        return name.decode()
    suffix = f'-{zlib.crc32(hostname):08x}'
    return name[:63 - len(suffix)].decode(errors='ignore') + suffix


def verify_publication(zc, probe):
    from zeroconf import IPVersion, ServiceBrowser, ServiceStateChange
    service = '_mobsya._tcp.local.'
    name = f'{expected_instance_name()}.{service}'
    appeared = threading.Event()

    def observe(zeroconf, service_type, name, state_change):
        if name.casefold() == expected_name and state_change == ServiceStateChange.Added:
            appeared.set()

    expected_name = name.casefold()
    browser = ServiceBrowser(zc, service, handlers=[observe])
    try:
        assert appeared.wait(12), f'Could not browse {name}'
        info = zc.get_service_info(service, name, timeout=12000)
        assert info is not None, f'Could not resolve {name}'
        addresses = info.parsed_addresses(IPVersion.V4Only)
        assert addresses, f'Missing IPv4 address for {name}'
        check_handshakes(probe, addresses[0], info.port, int(info.properties[b'ws-port']),
                         info.properties[b'uuid'].decode())
    finally:
        browser.cancel()


@contextmanager
def dns_command(*args):
    process = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        yield process
    finally:
        if process.poll() is None:
            process.terminate()
        process.wait(timeout=5)
        process.stdout.close()


def wait_output(process, pattern):
    deadline = time.monotonic() + 12
    output = b''
    while time.monotonic() < deadline:
        if not select.select([process.stdout], [], [], max(0, deadline - time.monotonic()))[0]:
            break
        data = os.read(process.stdout.fileno(), 4096)
        if not data:
            break
        output += data
        if re.search(pattern, output):
            return output.decode()
    raise AssertionError(f'{process.args!r} did not report {pattern!r}: {output!r}')


def apple_dns(*args):
    return dns_command('dns-sd', *args)


def apple_ipv4_address(host):
    # Resolve the SRV target through Bonjour, just as TDM does for the simulator.
    # The IF column can be -1 on macOS runners.
    # Interfaces without an A record can report "Add ... 0.0.0.0 ... No Such Record".
    pattern = r'\bAdd\s+\S+\s+-?\d+\s+\S+\s+([1-9]\d*(?:\.\d+){3})\s'
    with apple_dns('-G', 'v4', host) as lookup:
        output = wait_output(lookup, pattern.encode())
    return re.search(pattern, output)[1]


def exercise_apple(daemon, probe, listener, label):
    instance = expected_instance_name()
    register = ['-R', label, '_aseba._tcp', 'local.', str(listener.getsockname()[1]),
                'type=Dummy Node', 'protovers=5']
    with apple_dns(*register) as first:
        wait_output(first, b'registered and active')
        with running(daemon):
            with apple_dns('-B', '_mobsya._tcp', 'local.') as browse:
                wait_output(browse, re.escape(instance.encode()))
            with apple_dns('-L', instance, '_mobsya._tcp', 'local.') as lookup:
                output = wait_output(lookup, rb'(?m)^(?=[^\n]*uuid=[0-9a-f-]{36})(?=[^\n]*ws-port=\d+).*\n')
            host, port = re.search(r'can be reached at (\S+):(\d+)', output).groups()
            check_handshakes(probe, apple_ipv4_address(host), int(port),
                             int(re.search(r'ws-port=(\d+)', output)[1]), re.search(r'uuid=([0-9a-f-]+)', output)[1])
            verify_simulator_connection(listener)
            # Wait for the withdrawal before publishing an identical instance.
            with apple_dns('-B', '_aseba._tcp', 'local.') as browse:
                wait_output(browse, rb'Add[^\n]*' + re.escape(label.encode()))
                first.terminate()
                first.wait(timeout=5)
                wait_output(browse, rb'Rmv[^\n]*' + re.escape(label.encode()))
            with apple_dns(*register):
                verify_simulator_connection(listener)


def withdraw_simulator(zc, info, label):
    if sys.platform != 'linux':
        zc.unregister_service(info)
        return

    # Avahi can merge an immediate reannouncement with the cached instance.
    # Observe the same IPv4 service before and after sending the goodbye.
    name = re.escape(label.replace(' ', r'\032').encode())
    service = rb';[^;\n]+;IPv4;' + name + rb';_aseba\._tcp;local\n'
    with dns_command('avahi-browse', '-p', '_aseba._tcp') as browse:
        wait_output(browse, rb'(?m)^\+' + service)
        zc.unregister_service(info)
        wait_output(browse, rb'(?m)^-' + service)


def verify_simulator_connection(listener):
    listener.settimeout(15)
    connection, _ = listener.accept()
    connection.settimeout(10)
    try:
        assert connection.recv(64), 'TDM closed the Aseba connection before sending a message'
        listener.settimeout(0.5)
        try:
            duplicate, _ = listener.accept()
        except socket.timeout:
            return
        duplicate.close()
        raise AssertionError('TDM opened two connections to the same simulator')
    finally:
        connection.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('daemon', type=Path)
    parser.add_argument('probe', type=Path)
    args = parser.parse_args()
    label = f'Dummy Node {uuid.uuid4().hex[:8]}'
    with socket.socket() as listener:
        listener.bind(('', 0))
        listener.listen()
        if sys.platform == 'darwin':
            exercise_apple(args.daemon.resolve(), args.probe.resolve(), listener, label)
            return
        from zeroconf import IPVersion, ServiceInfo, Zeroconf
        ip = local_address()
        with Zeroconf(interfaces=[ip], ip_version=IPVersion.V4Only) as zc:
            service = '_aseba._tcp.local.'
            info = ServiceInfo(service, f'{label}.{service}', addresses=[socket.inet_aton(ip)],
                               server=f'tdm-test-{uuid.uuid4().hex[:8]}.local.', port=listener.getsockname()[1],
                               properties={'type': 'Dummy Node', 'protovers': '5'})
            if sys.platform == 'linux':
                # Let Avahi expire the simulator within wait_output's 12-second
                # deadline even if it misses the multicast goodbye.
                info.host_ttl = info.other_ttl = 5
            zc.register_service(info)
            try:
                with running(args.daemon.resolve()):
                    verify_publication(zc, args.probe.resolve())
                    verify_simulator_connection(listener)
                    withdraw_simulator(zc, info, label)
                    # Avahi confirmed removal, but zeroconf may still cache our
                    # own randomly named instance and reject it as a conflict.
                    zc.register_service(info, cooperating_responders=sys.platform == 'linux')
                    verify_simulator_connection(listener)
            finally:
                zc.unregister_service(info)


if __name__ == '__main__':
    main()
