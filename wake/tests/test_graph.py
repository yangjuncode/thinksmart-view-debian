# SPDX-License-Identifier: GPL-3.0-or-later
import json
import os
import re
import signal
import subprocess as sp
import sys
import tempfile
import time
from pathlib import Path

STATUS = re.compile(r'healthy=(\d) connected=(\d) listening=(\d) generation=(\d+) dropped=(\d+) '
                    r'samples=(\d+) blocks=(\d+) mismatched=(\d+) error=(.*)')
KEYS = ('healthy', 'connected', 'listening', 'generation', 'dropped', 'samples', 'blocks', 'mismatched')


def wait_for(predicate, timeout=5.0):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        value = predicate()
        if value:
            return value
        time.sleep(.05)
    return None


def ctl(out, *args):
    return json.loads(sp.check_output([out / 'thinksmart-audioctl', *args], timeout=6))


def status(out):
    return ctl(out, 'status', '--json')


def alsa_config(root, etc):
    plugin = None
    for candidate in (Path('/usr/lib/alsa-lib'), Path('/usr/lib/x86_64-linux-gnu/alsa-lib'),
                      Path('/usr/lib/aarch64-linux-gnu/alsa-lib')):
        if (candidate / 'libasound_module_pcm_pipewire.so').exists():
            plugin = candidate
            break
    if not plugin:
        raise AssertionError('alsa pipewire plugin not found')
    conf = root / 'asound.conf'
    conf.write_text(f'<{etc}/asound.conf>\n'
                    f'pcm_type.pipewire {{ lib "{plugin}/libasound_module_pcm_pipewire.so" }}\n'
                    f'ctl_type.pipewire {{ lib "{plugin}/libasound_module_ctl_pipewire.so" }}\n')
    os.environ['ALSA_CONFIG_PATH'] = str(conf)


class Client:
    def __init__(self, out, root, captured):
        env = dict(os.environ, XDG_RUNTIME_DIR=str(root), HOME=str(root))
        self.log = captured
        self.proc = sp.Popen([str(out / 'wake-graph-client')], stdout=captured, stderr=sp.STDOUT,
                             text=True, bufsize=1, env=env)
        self.last = None

    def pump(self):
        self.log.seek(0)
        for raw in self.log:
            if raw.startswith('status '):
                self.last = raw
        self.log.seek(0, os.SEEK_END)

    def snapshot(self):
        self.pump()
        if not self.last:
            return None
        match = STATUS.search(self.last)
        if not match:
            return None
        values = dict(zip(KEYS, (int(match.group(i)) for i in range(1, 9))))
        values['error'] = match.group(9)
        values['line'] = self.last.strip()
        return values

    def blocks(self):
        state = self.snapshot()
        return state['blocks'] if state else 0

    def toggle(self):
        self.proc.send_signal(signal.SIGUSR1)

    def stop(self):
        if self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(5)
            except sp.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(2)


def links(root):
    env = dict(os.environ, XDG_RUNTIME_DIR=str(root))
    dump = json.loads(sp.check_output(['pw-dump'], timeout=10, text=True, env=env))
    nodes = {}
    for item in dump:
        if item.get('type') != 'PipeWire:Interface:Node':
            continue
        name = item['info']['props'].get('node.name')
        if name:
            nodes[name] = item['id']
    target = nodes.get('thinksmart.aec.source')
    stream = nodes.get('thinksmart.wake.capture')
    own = []
    for item in dump:
        if item.get('type') != 'PipeWire:Interface:Link':
            continue
        info = item['info']
        if stream and info.get('input-node-id') == stream:
            own.append((info.get('output-node-id'), info.get('input-node-id'), info.get('state')))
    return target, stream, own


def run(root, out):
    procs = []

    def start(*args, **kw):
        proc = sp.Popen(args, **kw)
        procs.append(proc)
        return proc

    etc = Path(__file__).resolve().parents[2] / 'image/voice-rootfs/etc'
    config = root / 'pipewire/pipewire.conf.d'
    config.mkdir(parents=True)
    hw = (etc / 'pipewire/pipewire.conf.d/50-thinksmart-hw.conf').read_text()
    hw = hw.replace('api.alsa.pcm.source', 'audiotestsrc').replace('api.alsa.pcm.sink', 'support.null-audio-sink')
    assert 'api.alsa.pcm.' not in hw
    (config / 'fixture.conf').write_text(
        'context.spa-libs = { audiotestsrc = audiotestsrc/libspa-audiotestsrc }\n' + hw)
    (config / 'graph.conf').write_text((etc / 'pipewire/pipewire.conf.d/60-thinksmart-aec.conf').read_text())
    (root / 'wireplumber').symlink_to(etc / 'wireplumber')
    alsa_config(root, etc)

    os.environ['XDG_DATA_HOME'] = str(etc.parent / 'usr/share')
    start('pipewire')
    assert wait_for(lambda: (root / 'pipewire-0').exists()), 'pipewire did not start'
    start('wireplumber', '-p', 'policy')
    state = root / 'settings.json'
    audio = start(out / 'thinksmart-audio-control-test', state)

    def audio_up():
        return sp.run(['busctl', '--user', 'status', 'org.thinksmart.Audio1'],
                      stdout=sp.DEVNULL, stderr=sp.DEVNULL).returncode == 0

    assert wait_for(audio_up), 'Audio1 did not appear'
    ctl(out, 'set', 'aec', 'on', 'enhancement', 'on')

    log = tempfile.TemporaryFile('a+t', dir=root)
    client = Client(Path(sys.argv[1]).resolve(), root, log)
    procs.append(client.proc)
    last = None
    try:
        assert wait_for(lambda: client.blocks() >= 10, 4.0), 'no 10 blocks within 4 s'
        snapshot = client.snapshot()
        last = snapshot
        assert snapshot['mismatched'] == 0, 'callback block size is not 160'

        target, stream, own = links(root)
        assert target and stream, 'fixture nodes missing'
        assert len(own) == 1, f'expected exactly one input link, got {own}'
        assert own[0][0] == target and own[0][2] == 'active', f'wrong source or inactive: {own}'

        ctl(out, 'set', 'aec', 'off')
        assert wait_for(lambda: not client.snapshot()['connected'] and not status(out)['CaptureActive']), 'AEC off'
        before = client.blocks()
        time.sleep(.35)
        assert client.blocks() == before, 'blocks continued while capture was idle'

        ctl(out, 'set', 'aec', 'on')
        assert wait_for(lambda: client.blocks() >= before + 10, 5.0), 'no blocks after AEC on again'

        client.toggle()
        assert wait_for(lambda: not client.snapshot()['connected'] and not status(out)['CaptureActive'])
        assert links(root)[1] is None
        quiet = client.blocks()
        client.toggle()
        assert wait_for(lambda: client.blocks() >= quiet + 10, 5.0), 'no recovery after re-enable'

        last = client.snapshot()
        before_stop = last['generation']
        audio.terminate()
        audio.wait(3)
        assert wait_for(lambda: client.snapshot()['healthy'] == 0, 3.0), 'health stayed up after Audio1 stopped'

        quiet = client.blocks()
        audio = start(out / 'thinksmart-audio-control-test', state)
        assert wait_for(audio_up), 'Audio1 restart failed'
        assert wait_for(lambda: client.blocks() >= quiet + 10, 5.0), 'no blocks after Audio1 restart'
        last = client.snapshot()
        assert last['generation'] > before_stop, 'generation did not advance after restart'
        print('PASS: isolated capture graph')
    except Exception:
        state = client.snapshot() or last
        if state:
            print('last status:', state['line'], file=sys.stderr)
        raise
    finally:
        client.stop()
        for proc in reversed(procs):
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(2)
                except sp.TimeoutExpired:
                    proc.kill()
                    proc.wait(2)


if __name__ == '__main__':
    if len(sys.argv) == 3:
        with tempfile.TemporaryDirectory() as root:
            env = dict(GIO_USE_VFS='local', PATH=os.environ['PATH'], HOME=root, XDG_RUNTIME_DIR=root,
                       XDG_CONFIG_HOME=root, XDG_STATE_HOME=str(Path(root) / 'state'), PIPEWIRE_RUNTIME_DIR=root)
            sys.exit(sp.call(['dbus-run-session', '--', sys.executable, __file__, *sys.argv[1:], root], env=env))
    assert os.environ['XDG_RUNTIME_DIR'] == sys.argv[3] == os.environ['HOME']
    run(Path(sys.argv[3]), Path(sys.argv[2]).resolve())
