# SPDX-License-Identifier: GPL-3.0-or-later
import json
import os
import subprocess as sp
import sys
import tempfile
import time
from pathlib import Path

def call(method, *args):
    r = sp.run(['busctl','--user','call','org.thinksmart.Audio1','/org/thinksmart/Audio1','org.thinksmart.Audio1',method,*args],
               capture_output=True, text=True)
    return r

def wait_for(predicate):
    until = time.monotonic() + 5
    while time.monotonic() < until:
        if predicate():
            return
        time.sleep(.05)
    raise AssertionError('timeout')


def alsa_config(root, etc):
    plugin = None
    for candidate in (Path('/usr/lib/alsa-lib'), Path('/usr/lib/x86_64-linux-gnu/alsa-lib'),
                      Path('/usr/lib/aarch64-linux-gnu/alsa-lib')):
        if (candidate / 'libasound_module_pcm_pipewire.so').exists():
            plugin = candidate
            break
    assert plugin, 'alsa pipewire plugin not found'
    conf = root / 'asound.conf'
    conf.write_text(f'<{etc}/asound.conf>\n'
                    f'pcm_type.pipewire {{ lib "{plugin}/libasound_module_pcm_pipewire.so" }}\n'
                    f'ctl_type.pipewire {{ lib "{plugin}/libasound_module_ctl_pipewire.so" }}\n')
    os.environ['ALSA_CONFIG_PATH'] = str(conf)
    return conf


def run(root, out):
    procs = []
    def start(*args, **kw):
        p = sp.Popen(args, **kw)
        procs.append(p)
        return p

    def ctl(*args):
        return json.loads(sp.check_output([out / 'thinksmart-audioctl', *args], timeout=6))

    def status():
        return ctl('status', '--json')

    def check(**expected):
        def ready():
            current = status()
            return all(current[k] == v for k, v in expected.items())
        try:
            wait_for(ready)
        except AssertionError:
            print('expected', expected, 'got', status())
            raise

    try:
        cfg = root / 'pipewire/pipewire.conf.d'
        cfg.mkdir(parents=True)
        etc = Path(__file__).resolve().parents[1] / 'image/voice-rootfs/etc'
        hw = (etc / 'pipewire/pipewire.conf.d/50-thinksmart-hw.conf').read_text()
        hw = hw.replace('api.alsa.pcm.source', 'audiotestsrc').replace('api.alsa.pcm.sink', 'support.null-audio-sink')
        assert 'api.alsa.pcm.' not in hw
        (cfg / 'external.conf').write_text('''
context.objects = [
  { factory = adapter args = {
    factory.name = support.null-audio-sink node.name = test.external
    media.class = Audio/Sink audio.position = [ FL FR ] priority.session = 1
  } }
]
''')
        (cfg / 'fixture.conf').write_text('context.spa-libs = { audiotestsrc = audiotestsrc/libspa-audiotestsrc }\n' + hw)
        (cfg / 'graph.conf').write_text((etc / 'pipewire/pipewire.conf.d/60-thinksmart-aec.conf').read_text())
        (root / 'wireplumber').symlink_to(etc / 'wireplumber')
        alsa_config(root, etc)
        start('pipewire')
        wait_for((root / 'pipewire-0').exists)
        os.environ['XDG_DATA_HOME'] = str(etc.parent / 'usr/share')
        start('wireplumber', '-p', 'policy')
        state = root / 'settings.json'
        daemon = start(out / 'thinksmart-audio-control-test', state)
        wait_for(lambda: sp.run(['busctl', '--user', 'status', 'org.thinksmart.Audio1'], stdout=sp.DEVNULL, stderr=sp.DEVNULL).returncode == 0)
        check(Healthy=True, CaptureActive=False, ReferenceActive=False, EnhancementEnabled=True, AecEnabled=True)
        watch = start(out / 'thinksmart-audioctl', 'watch', stdout=sp.PIPE)
        time.sleep(.1)
        for aec in (False, True):
            for enhance in (False, True):
                ctl('set', 'aec', 'on' if aec else 'off', 'enhancement', 'on' if enhance else 'off')
                check(AecEnabled=aec, EnhancementEnabled=enhance, CaptureActive=False)
        watch.terminate()
        assert json.loads(watch.communicate(timeout=2)[0].splitlines()[0])['AecEnabled'] is False
        bad = sp.run(['busctl','--user','call','org.thinksmart.Audio1','/org/thinksmart/Audio1','org.thinksmart.Audio1','SetEnabled','a{sb}','2','AecEnabled','false','Unknown','false'])
        assert bad.returncode != 0 and status()['AecEnabled']
        play = start('pw-play', '--rate=48000', '--channels=1', '--raw', '--format=s16', '-', stdin=sp.PIPE, bufsize=0)
        import threading
        def play_audio(proc):
            try:
                for _ in range(1000):
                    proc.stdin.write(b'\x00\x10\x00\xf0' * 240)
            except BrokenPipeError:
                pass
        threading.Thread(target=play_audio,args=(play,),daemon=True).start()
        check(ReferenceActive=True, CaptureActive=False, AecActive=False)
        rec = start('pw-record','--rate=16000','--channels=1','--raw', '--format=s16','-',stdout=sp.DEVNULL)
        check(Healthy=True, CaptureActive=True, AecActive=True, EnhancementActive=True)
        pid = daemon.pid
        nodes = json.loads(sp.check_output(['pw-dump'], timeout=5))
        cap = next(obj['id'] for obj in nodes
                   if obj.get('type') == 'PipeWire:Interface:Node'
                   and obj['info']['props'].get('node.name') == 'thinksmart.aec.capture')
        r = sp.run(['pw-cli', 'destroy', str(cap)], capture_output=True, text=True, timeout=5)
        assert r.returncode == 0, r.stderr
        wait_for(lambda: status()['Healthy'] is False and bool(status()['LastError']))
        assert rec.poll() is None and daemon.poll() is None and daemon.pid == pid
        wait_for(lambda: status()['Healthy'] is True and status()['CaptureActive'] is True)
        assert daemon.poll() is None and daemon.pid == pid, (daemon.returncode, pid)
        check(Healthy=True, LastError='', CaptureActive=True, AecActive=True)
        for channel in ('FL', 'FR'):
            sp.run(['pw-link', '-d', f'thinksmart.hw.mic:capture_{channel}',
                    f'thinksmart.aec.capture:input_{channel}'], check=True, timeout=3)
        check(Healthy=False, LastError='Microphone stalled')
        check(Healthy=True, LastError='', CaptureActive=True, AecActive=True)
        assert rec.poll() is None and daemon.poll() is None and daemon.pid == pid
        ctl('set','enhancement','off')
        check(AecActive=True, EnhancementActive=False)
        ctl('set','aec','off','enhancement','on')
        check(AecActive=False, EnhancementActive=True, ReferenceActive=False)
        play.terminate()
        play.wait(2)
        ctl('set','aec','on')
        check(CaptureActive=True, EnhancementActive=True, AecActive=False)
        second = start('pw-record', '--rate=16000', '--channels=1', '--format=s16', '--raw', '-', stdout=sp.PIPE)
        import select
        assert select.select([second.stdout], [], [], 3)[0]
        assert any(second.stdout.read(32000)), 'silent default source'
        second.terminate()
        second.wait(2)
        check(CaptureActive=True)
        rec.terminate()
        rec.wait(2)
        check(CaptureActive=False, EnhancementActive=False)
        ctl('set','aec','off')
        daemon.terminate()
        daemon.wait(2)
        time.sleep(.25)
        fallback = start('pw-record', '--raw', '--rate=16000', '--channels=1', '-', stdout=sp.PIPE)
        direct = start('pw-record', '--target=thinksmart.hw.mic', '--raw', '--rate=16000', '--channels=1', '-', stdout=sp.DEVNULL)
        time.sleep(.5)
        links = sp.check_output(['pw-link','-l'], text=True)
        assert 'thinksmart.hw.mic:' not in links, links
        direct.terminate()
        direct.wait(2)
        fallback.terminate()
        fallback.wait(2)
        restarted = start(out / 'thinksmart-audio-control-test', state)
        time.sleep(.4)
        check(AecEnabled=False, EnhancementEnabled=True, Healthy=True)
        before = status()
        r = call('SetEnabled', 'a{sb}', '0')
        assert r.returncode == 0, r.stderr
        assert status() == before, (status(), before)
        r = call('SetEnabled', 'a{sb}', '1', 'AecEnabled', 'false')
        assert r.returncode == 0, r.stderr
        assert status() == before, (status(), before)
        restarted.terminate()
        restarted.wait(2)
        time.sleep(.2)
        parent = root / 'cfgdir'
        parent.mkdir()
        state = parent / 'audio-control.json'
        cfg_daemon = start(out / 'thinksmart-audio-control-test', state)
        wait_for(lambda: sp.run(['busctl','--user','status','org.thinksmart.Audio1'], stdout=sp.DEVNULL, stderr=sp.DEVNULL).returncode == 0)
        check(AecEnabled=True, EnhancementEnabled=True, Healthy=True)
        play = start('pw-play', '--rate=48000', '--channels=1', '--raw', '--format=s16', '-', stdin=sp.PIPE, bufsize=0)
        threading.Thread(target=play_audio,args=(play,),daemon=True).start()
        rec = start('pw-record','--rate=16000','--channels=1','--raw', '--format=s16','-',stdout=sp.DEVNULL)
        check(Healthy=True, CaptureActive=True, AecActive=True, ReferenceActive=True, AecEnabled=True, EnhancementEnabled=True)
        import select
        watch = start(out / 'thinksmart-audioctl', 'watch', stdout=sp.PIPE)
        def watch_event(predicate):
            deadline = time.monotonic() + 4
            while time.monotonic() < deadline:
                if select.select([watch.stdout], [], [], .5)[0]:
                    candidate = json.loads(watch.stdout.readline())
                    if predicate(candidate):
                        return candidate
            raise AssertionError('watch event not received')
        ctl('set', 'aec', 'off')
        watch_event(lambda e: e['AecEnabled'] is False)
        ctl('set', 'aec', 'on')
        watch_event(lambda e: e['AecEnabled'] is True and e['AecActive'] is True)
        check(Healthy=True, CaptureActive=True, AecActive=True, ReferenceActive=True, AecEnabled=True, EnhancementEnabled=True)
        moved = root / 'cfgdir.moved'
        parent.rename(moved)
        r = call('SetEnabled', 'a{sb}', '1', 'AecEnabled', 'false')
        assert r.returncode != 0, r.stderr
        check(Healthy=False, AecEnabled=True, EnhancementEnabled=True, AecActive=True, ReferenceActive=True)
        assert status()['LastError'], status()
        line = watch_event(lambda e: e['Healthy'] is False and e['AecActive'] is True and e['LastError'])
        assert line['AecEnabled'] is True and line['EnhancementEnabled'] is True, line
        before = status()
        r = call('SetEnabled', 'a{sb}', '0')
        assert r.returncode == 0, r.stderr
        check(Healthy=False, AecEnabled=True, EnhancementEnabled=True)
        r = call('SetEnabled', 'a{sb}', '1', 'AecEnabled', 'true')
        assert r.returncode == 0, r.stderr
        assert status() == before, (status(), before)
        watch.terminate()
        watch.wait(2)
        moved.rename(parent)
        r = call('SetEnabled', 'a{sb}', '1', 'AecEnabled', 'false')
        assert r.returncode == 0, r.stderr
        check(Healthy=True, AecEnabled=False, EnhancementEnabled=True, LastError='', CaptureActive=True)
        assert json.loads(state.read_text())['AecEnabled'] is False
        play.terminate()
        play.wait(2)
        rec.terminate()
        rec.wait(2)
        cfg_daemon.terminate()
        cfg_daemon.wait(2)
        time.sleep(.2)
        cfg_daemon = start(out / 'thinksmart-audio-control-test', state)
        time.sleep(.4)
        check(AecEnabled=False, EnhancementEnabled=True, Healthy=True, LastError='')
        cfg_daemon.terminate()
        cfg_daemon.wait(2)
        time.sleep(.2)
        state.write_text('{\n  "EnhancementEnabled" : true ,\n  "AecEnabled":\tfalse\n}\n')
        cfg_daemon = start(out / 'thinksmart-audio-control-test', state)
        wait_for(lambda: sp.run(['busctl','--user','status','org.thinksmart.Audio1'], stdout=sp.DEVNULL, stderr=sp.DEVNULL).returncode == 0)
        check(AecEnabled=False, EnhancementEnabled=True, Healthy=True)
        cfg_daemon.terminate()
        cfg_daemon.wait(2)
        for bad_text in ('{"AecEnabled":false,"AecEnabled":true}',
                         '{"AecEnabled":false}',
                         '{"AecEnabled":false,"EnhancementEnabled":1}',
                         '{"AecEnabled":false,"Unknown":true}',
                         '{"AecEnabled":false,"EnhancementEnabled":true} trailing'):
            state.write_text(bad_text)
            bad = sp.run([out / 'thinksmart-audio-control-test', state], capture_output=True, text=True, timeout=5)
            assert bad.returncode != 0, (bad_text, bad.returncode, bad.stderr)
        state.write_text('{"AecEnabled":false,"EnhancementEnabled":true}\n')
        cfg_daemon = start(out / 'thinksmart-audio-control-test', state)
        wait_for(lambda: sp.run(['busctl','--user','status','org.thinksmart.Audio1'], stdout=sp.DEVNULL, stderr=sp.DEVNULL).returncode == 0)
        check(AecEnabled=False, EnhancementEnabled=True, Healthy=True)
        cfg_daemon.terminate()
        cfg_daemon.wait(2)
        time.sleep(.2)
        prod = start(out / 'thinksmart-audio-control', state)
        wait_for(lambda: sp.run(['busctl','--user','status','org.thinksmart.Audio1'], stdout=sp.DEVNULL, stderr=sp.DEVNULL).returncode == 0)
        if os.geteuid() != 0:
            for method, args in (('GetStatus', []), ('SetEnabled', ['{}'])):
                r = sp.run(['gdbus','call','--session','--dest','org.thinksmart.Audio1',
                            '--object-path','/org/thinksmart/Audio1','--method','org.thinksmart.Audio1.'+method,
                            *args], capture_output=True, text=True)
                assert r.returncode != 0 and 'AccessDenied' in r.stderr, (method, r.returncode, r.stderr)
            assert json.loads(state.read_text())['AecEnabled'] is False
        else:
            r = call('GetStatus')
            assert r.returncode == 0, r.stderr
        prod.terminate()
        prod.wait(2)
        time.sleep(.2)
        dev_daemon = start(out / 'thinksmart-audio-control-test', state)
        wait_for(lambda: sp.run(['busctl','--user','status','org.thinksmart.Audio1'], stdout=sp.DEVNULL, stderr=sp.DEVNULL).returncode == 0)
        check(Healthy=True, CaptureActive=False, AecEnabled=False, EnhancementEnabled=True)
        ctl('set', 'aec', 'on')
        check(AecEnabled=True, Healthy=True)
        pcm = root / 'tone.raw'
        tones = bytearray()
        for i in range(48000 * 6):
            v = 1000 if (i // 48) % 2 == 0 else -1000
            tones += (v & 0xffff).to_bytes(2, 'little')
        pcm.write_bytes(tones)
        nodes = {}
        links = []
        def dump_graph():
            data = json.loads(sp.check_output(['pw-dump'], timeout=5))
            nodes.clear()
            links.clear()
            for obj in data:
                if obj.get('type') == 'PipeWire:Interface:Node':
                    props = obj['info'].get('props', {})
                    nodes[obj['id']] = (props.get('node.name'), props.get('media.class'), props.get('application.name'))
                elif obj.get('type') == 'PipeWire:Interface:Link':
                    links.append((obj['info']['output-node-id'], obj['info']['input-node-id']))
            return nodes, links
        def graph_ready():
            if not dump_graph():
                return False
            by = {}
            for nid, (name, cls, app) in nodes.items():
                if name:
                    by.setdefault(name, nid)
            if 'thinksmart.aec.sink' not in by or 'thinksmart.hw.spk' not in by or 'thinksmart.hw.mic' not in by:
                return False
            sink = by['thinksmart.aec.sink']
            ap = [nid for nid, (name, cls, app) in nodes.items() if name == 'alsa_playback.aplay' and cls == 'Stream/Output/Audio']
            return len(ap) == 3 and all((nid, sink) in links for nid in ap)
        def routed(output, input_name):
            dump_graph()
            return any(nodes[a][0] == output and nodes[b][0] == input_name for a, b in links)

        external = start('pw-play', '--target=test.external', '--properties={ node.name = test.player }',
                         '--rate=48000', '--channels=1', '--raw', '--format=s16', '-', stdin=sp.PIPE, bufsize=0)
        threading.Thread(target=play_audio, args=(external,), daemon=True).start()
        wait_for(lambda: routed('test.player', 'test.external'))
        external.terminate()
        external.wait(2)
        direct = start('pw-record', '--target=thinksmart.hw.mic', '--properties={ node.name = test.recorder }',
                       '--raw', '--rate=16000', '--channels=1', '-', stdout=sp.DEVNULL)
        wait_for(lambda: routed('thinksmart.aec.source', 'test.recorder'))
        assert not routed('thinksmart.hw.mic', 'test.recorder')
        direct.terminate()
        direct.wait(2)
        check(CaptureActive=False)
        rec_path = root / 'rec.raw'
        rec_err = open(root / 'rec.err', 'w')
        rec = start('arecord', '-D', 'default', '-f', 'S16_LE', '-r', '16000', '-c', '1', '-t', 'raw', '-d', '4', '-',
                    stdout=open(rec_path, 'wb'), stderr=rec_err)
        check(CaptureActive=True, EnhancementActive=True, AecActive=False, ReferenceActive=False, Healthy=True)
        play_procs = []
        for dev in ('default', 'speaker', 'ts_shared'):
            play_procs.append(start('aplay', '-D', dev, '-f', 'S16_LE', '-r', '48000', '-c', '1', '-t', 'raw', str(pcm),
                                    stderr=sp.PIPE, text=True))
        wait_for(graph_ready)
        check(CaptureActive=True, AecActive=True, ReferenceActive=True, EnhancementActive=True, Healthy=True)
        by_name = {}
        for nid, (name, cls, app) in nodes.items():
            if name:
                by_name.setdefault(name, nid)
        sink = by_name['thinksmart.aec.sink']
        hw_spk = by_name['thinksmart.hw.spk']
        hw_mic = by_name['thinksmart.hw.mic']
        spk_links = [(a, b) for a, b in links if b == hw_spk]
        spk_sources = {nodes[a][0] for a, _ in spk_links}
        assert spk_sources == {'thinksmart.aec.playback'}, (spk_sources, links)
        ref_id = by_name.get('thinksmart.aec.reference')
        assert ref_id is not None and (sink, ref_id) in links, links
        mic_links = [(a, b) for a, b in links if a == hw_mic]
        mic_sources = {nodes[b][0] for _, b in mic_links}
        assert mic_sources == {'thinksmart.aec.capture'}, (mic_sources, links)
        for p in play_procs:
            p.terminate()
            p.wait(2)
        check(CaptureActive=True, AecActive=False, EnhancementActive=True, ReferenceActive=False, Healthy=True)
        rec.wait(5)
        rec_err.close()
        err = (root / 'rec.err').read_text()
        assert rec.returncode == 0, err
        audio = rec_path.read_bytes()
        assert len(audio) >= 16000 * 4 and any(audio), (len(audio), err)
        check(CaptureActive=False, AecActive=False, EnhancementActive=False, ReferenceActive=False, Healthy=True)
        ctl('set', 'aec', 'off', 'enhancement', 'on')
        check(AecEnabled=False, EnhancementEnabled=True, Healthy=True)
        ctl('set', 'aec', 'on')
        check(AecEnabled=True, Healthy=True)
        dev_daemon.terminate()
        dev_daemon.wait(2)
        print('PASS: isolated audio graph and D-Bus')
    except Exception:
        sp.run(['wpctl','status','-n'],timeout=3)
        sp.run(['pw-link','-l'],timeout=3)
        raise
    finally:
        for p in reversed(procs):
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(2)
                except sp.TimeoutExpired:
                    p.kill()
                    p.wait()


if __name__ == '__main__':
    if len(sys.argv) == 2:
        with tempfile.TemporaryDirectory() as root:
            env = dict(GIO_USE_VFS='local', PATH=os.environ['PATH'], HOME=root, XDG_RUNTIME_DIR=root, XDG_CONFIG_HOME=root,
                       XDG_STATE_HOME=str(Path(root) / 'state'), PIPEWIRE_RUNTIME_DIR=root)
            sys.exit(sp.call(['dbus-run-session','--',sys.executable,__file__,sys.argv[1],root],env=env))
    assert os.environ['XDG_RUNTIME_DIR'] == sys.argv[2] == os.environ['HOME']
    run(Path(sys.argv[2]), Path(sys.argv[1]).resolve())
