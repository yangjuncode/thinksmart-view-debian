#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the existing local-only WayVNC desktop over SSH without sending input."""
import argparse
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time


def check(client):
    def read(n):
        data = client.recv(n, socket.MSG_WAITALL)
        if len(data) != n:
            raise RuntimeError('Incomplete VNC handshake')
        return data

    version = read(12)
    if version != b'RFB 003.008\n':
        raise RuntimeError('Unexpected WayVNC protocol version')
    client.sendall(version)
    if 1 not in read(read(1)[0]):
        raise RuntimeError('Unexpected local WayVNC configuration')
    client.sendall(bytes([1]))
    if read(4) != bytes(4):
        raise RuntimeError('WayVNC rejected the client')
    client.sendall(bytes([1]))  # Shared desktop, preserve existing clients.
    width, height = struct.unpack('>HH', read(24)[:4])
    if (width, height) not in ((800, 1280), (1280, 800)):
        raise RuntimeError(f'Unexpected desktop size {width}x{height}')
    print(f'SSH forwarding and shared WayVNC handshake OK {width}x{height}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('host')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / 'vnc'
        tunnel = subprocess.Popen(['ssh', '-N', '-o', 'BatchMode=yes', '-o', 'ExitOnForwardFailure=yes',
                                   '-L', f'{path}:127.0.0.1:5900', '--', args.host])
        try:
            for _ in range(100):
                if tunnel.poll() is not None:
                    raise RuntimeError('SSH exited before tunnel setup')
                if path.exists():
                    break
                time.sleep(.1)
            with socket.socket(socket.AF_UNIX) as client:
                client.settimeout(5)
                client.connect(str(path))
                check(client)
        finally:
            tunnel.terminate()
            tunnel.wait(timeout=5)


if __name__ == '__main__':
    main()
