#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import math
import os
from pathlib import Path
import socket
import struct
import subprocess as sp
import tempfile
import time


def wait_for(predicate, seconds=5):
    deadline = time.monotonic() + seconds
    while not predicate():
        if time.monotonic() > deadline:
            raise TimeoutError(predicate)
        time.sleep(.025)


def receive(n):
    data = stream.read(n)
    if len(data) != n:
        raise EOFError
    return data


def connect():
    assert receive(12) == b'RFB 003.008\n'
    client.sendall(b'RFB 003.008\n')
    assert 1 in receive(receive(1)[0])
    client.sendall(b'\x01')
    assert receive(4) == bytes(4)
    client.sendall(b'\x01')
    width, height, name = struct.unpack('>HH16xI', receive(24))
    receive(name)
    assert (width, height) == (800, 1280)
    client.sendall(struct.pack('>B3xBBBBHHHBBB3x', 0, 32, 24, 0, 1, 255, 255, 255, 16, 8, 0))
    client.sendall(struct.pack('>BBHi', 2, 0, 1, 0))


def sample_candidates():
    client.sendall(struct.pack('>BBHHHH', 3, 0, 416, 832, 300, 80))
    kind, count = struct.unpack('>BxH', receive(4))
    assert kind == 0 and count > 0
    image = bytearray()
    for _ in range(count):
        x, y, w, h, encoding = struct.unpack('>HHHHi', receive(12))
        assert encoding == 0 and w <= 800 and h <= 1280
        data = receive(w * h * 4)
        for row in range(max(0, 832 - y), min(h, 912 - y)):
            start = (row * w + max(0, 416 - x)) * 4
            end = (row * w + min(w, 716 - x)) * 4
            if end > start:
                image.extend(data[start:end])
    assert len(image) == 300 * 80 * 4
    return image


def click(x, y):
    for button in (0, 1, 0):
        client.sendall(struct.pack('>BBHH', 5, button, int(x), int(y)))
        time.sleep(.035)
    time.sleep(.12)


def letters(text):
    for ch in text:
        for row, keys in enumerate(('qwertyuiop', 'asdfghjkl', 'zxcvbnm')):
            if ch in keys:
                click(8 + (keys.index(ch) + (.5, 1, 2)[row]) * 78.4, 964 + row * 88)
                break
        else:
            raise ValueError(ch)


def run(*args):
    return sp.check_output(args, timeout=5, text=True).strip()


def control(command):
    return run('./thinksmart-ime-control', command)


def pss():
    return next(int(line.split()[1]) for line in Path(f'/proc/{ime.pid}/smaps_rollup').read_text().splitlines()
                if line.startswith('Pss:'))


def pixels(region):
    return sp.check_output(['grim', '-t', 'ppm', '-g', region, '-'], timeout=4)


def stats(label, samples):
    samples = sorted(samples)
    print(label, len(samples), *(round(samples[math.ceil(q * len(samples)) - 1], 2) for q in (.5, .95)))


def exercise():
    wait_for(lambda: 'visible=visible' in control('status'))
    time.sleep(.6)
    print('initial_pss_kib', pss())
    run('grim', 'initial.png')
    click(120, 1228)
    time.sleep(2)
    print('loaded_pss_kib', pss())
    if os.getenv('IME_FRAME_TEST') == '1':
        for _ in range(50):
            letters('n')
            click(732, 1140)
        callbacks = [int(line.split()[1]) / 1000 for line in Path('session.log').read_text().splitlines()
                     if line.startswith('candidate_frame_us ')]
        assert len(callbacks) == 50
        stats('candidate_frame_no_capture_ms', callbacks)
    empty = sample_candidates()
    updates = []
    for _ in range(20):
        for button in (0, 1):
            client.sendall(struct.pack('>BBHH', 5, button, 557, 1140))
            time.sleep(.04)
        start = time.monotonic_ns()
        client.sendall(struct.pack('>BBHH', 5, 0, 557, 1140))
        wait_for(lambda: sample_candidates() != empty, 2)
        updates.append((time.monotonic_ns() - start) / 1e6)
        click(732, 1140)
        wait_for(lambda: sample_candidates() == empty, 2)
    stats('candidate_vnc_ms', updates)
    callbacks = [int(line.split()[1]) / 1000 for line in Path('session.log').read_text().splitlines()
                 if line.startswith('candidate_frame_us ')]
    if callbacks:
        assert len(callbacks) == (70 if os.getenv('IME_FRAME_TEST') == '1' else 20)
        stats('candidate_frame_with_capture_ms', callbacks[-20:])
    letters('shi')
    words = '416,832 300x80'
    first = pixels(words)
    click(775, 872)
    wait_for(lambda: pixels(words) != first, 2)
    click(741, 872)
    wait_for(lambda: pixels(words) == first, 2)
    for _ in range(3):
        click(732, 1140)
    letters('nihaoshijie')

    run('grim', 'candidates.png')
    click(340, 1228)
    time.sleep(.4)
    run('grim', 'commit.png')
    def check(index):
        wait_for(lambda: f'pass-{index}' in Path('session.log').read_text().splitlines(), 2)
        print('matched', index)

    check(0)
    click(320, 164)
    letters('xi')
    click(45, 1228)
    click(47, 964)
    click(45, 1228)
    letters('an')
    click(460, 872)
    check(1)
    click(320, 208)
    letters('q')
    click(60, 1140)
    letters('az')
    click(45, 1228)
    click(47, 876)
    click(752, 876)
    click(125, 964)
    check(2)
    click(320, 252)
    letters('nihax')
    click(732, 1140)
    letters('o')
    click(710, 1228)
    check(3)
    click(320, 340)
    for x, y in ((136, 948), (400, 948), (660, 948), (400, 1164)):
        click(x, y)
    check(4)
    print('after_commit', control('status'))
    samples, frames = [], []
    region = '8,912 250x68'
    opened = pixels(region)
    for _ in range(20):
        assert control('hide') == 'hidden'
        assert sp.run(['./thinksmart-ime-control', 'hide'], stdout=sp.DEVNULL).returncode == 1
        wait_for(lambda: pixels(region) != opened, 2)
        start = time.monotonic_ns()
        assert control('show') == 'visible'
        samples.append((time.monotonic_ns() - start) / 1e6)
        wait_for(lambda: pixels(region) == opened, 2)
        frames.append((time.monotonic_ns() - start) / 1e6)
    stats('show_ack_ms', samples)
    stats('show_capture_ms', frames)
    print('reopened_pss_kib', pss())
    run('grim', 'reopened.png')
    assert sp.run(['./thinksmart-ime'], timeout=3, stderr=log).returncode == 3
    assert control('hide') == 'hidden'
    time.sleep(.3)
    sched = Path(f'/proc/{ime.pid}/schedstat')
    before = int(sched.read_text().split()[2])
    time.sleep(5)
    print('hidden_schedules_5s', int(sched.read_text().split()[2]) - before)
    assert control('show') == 'visible'
    wait_for(lambda: pixels(region) == opened, 2)
    click(320, 164)
    letters('shi')
    run('wlr-randr', '--output', 'HEADLESS-1', '--transform', '90')
    time.sleep(.7)
    run('grim', 'landscape.png')
    run('wlr-randr', '--output', 'HEADLESS-1', '--transform', 'normal')
    time.sleep(.7)
    run('grim', 'portrait.png')
    assert 'visible=visible' in control('status')
    assert control('quit') == 'bye'
    assert ime.wait(timeout=5) == 0
    if Path('thinksmart-keyboard-session').exists():
        fallback()


def fallback():
    root = Path(runtime)
    (root / 'keyboard.conf').write_text('backend=touch-ime\n')
    for name in ('thinksmart-keyboard', 'thinksmart-keyboard-session', 'thinksmart-keyboard-stock'):
        script = Path(name).read_text().replace('/usr/local/bin', runtime).replace(
            '/etc/thinksmart/keyboard.conf', runtime + '/keyboard.conf')
        (root / name).write_text(script)
        (root / name).chmod(0o700)
    (root / 'thinksmart-ime-control').symlink_to(Path.cwd() / 'thinksmart-ime-control')
    (root / 'thinksmart-ime').write_text('#!/bin/sh\n./thinksmart-ime "$@" || exit $?\nexit 1\n')
    (root / 'thinksmart-ime').chmod(0o700)
    entry = str(root / 'thinksmart-keyboard')
    supervisor = launch(str(root / 'thinksmart-keyboard-session'))
    wait_for(lambda: any(root.glob('ime-*.sock')))
    time.sleep(.4)
    run(entry, 'show')
    assert 'visible=visible' in run(entry, 'status')
    assert control('quit') == 'bye'
    assert supervisor.wait(timeout=5) == 0
    time.sleep(.6)
    assert 'backend=stock visible=visible' in run(entry, 'status')
    sample = '8,1170 240x80'
    original = pixels(sample)
    run(entry, 'show')
    run(entry, 'hide')
    wait_for(lambda: pixels(sample) != original)
    assert sp.run([entry, 'hide'], timeout=3).returncode == 1
    run(entry, 'show')
    wait_for(lambda: pixels(sample) == original)
    run(entry, 'hide')
    print('stock_fallback_ok')


with tempfile.TemporaryDirectory(dir='/tmp', prefix='ime-') as runtime, open('session.log', 'w') as log:
    processes = []

    def launch(*args):
        proc = sp.Popen(args, stdout=log, stderr=log, stdin=sp.DEVNULL)
        processes.append(proc)
        return proc

    for key in ('WAYLAND_DISPLAY', 'WAYLAND_SOCKET', 'DISPLAY', 'DBUS_SESSION_BUS_ADDRESS'):
        os.environ.pop(key, None)
    os.environ.update(XDG_RUNTIME_DIR=runtime, HOME=runtime, XDG_CONFIG_HOME=runtime,
                      XDG_DATA_HOME=runtime + '/data', XDG_CACHE_HOME=runtime + '/cache',
                      WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1', WLR_RENDERER='pixman',
                      GDK_BACKEND='wayland', GSK_RENDERER='cairo', GTK_IM_MODULE='wayland')
    Path(runtime, 'autostart').touch()
    try:
        launch('labwc', '-C', runtime)
        wait_for(lambda: any(p.is_socket() for p in Path(runtime).glob('wayland-*')))
        os.environ['WAYLAND_DISPLAY'] = next(p.name for p in Path(runtime).glob('wayland-*') if p.is_socket())
        print(run('./probe').splitlines()[-1])
        run('wlr-randr', '--output', 'HEADLESS-1', '--custom-mode', '800x1280')
        path = runtime + '/vnc'
        launch('wayvnc', '-C', '/dev/null', '-u', path)
        wait_for(lambda: Path(path).is_socket())
        with socket.socket(socket.AF_UNIX) as client:
            client.settimeout(5)
            client.connect(path)
            stream = client.makefile('rb')
            connect()
            ime = launch('./thinksmart-ime')
            wait_for(lambda: any(Path(runtime).glob('ime-*.sock')))
            launch('./form')
            exercise()
    finally:
        for proc in reversed(processes):
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=5)
