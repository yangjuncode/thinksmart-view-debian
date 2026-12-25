# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib
import json
import os
from pathlib import Path
import queue
import subprocess as sp
import sys
import tempfile
import threading
import time
from contextlib import ExitStack
from gi.repository import Gio, GLib


if len(sys.argv) == 4:
    with tempfile.TemporaryDirectory() as temp:
        env = dict(PATH=os.environ['PATH'], GIO_USE_VFS='local', HOME=temp, XDG_RUNTIME_DIR=temp, PIPEWIRE_RUNTIME_DIR=temp,
                   XDG_CONFIG_HOME=temp, XDG_STATE_HOME=temp,
                   WAKE_WORDS=os.environ.get('WAKE_WORDS', ''), WAKE_FIXTURES=os.environ.get('WAKE_FIXTURES', ''))
        sys.exit(sp.call(['dbus-run-session', '--', sys.executable, __file__, *sys.argv[1:], temp], env=env))

out, models, pcm, root = map(Path, sys.argv[1:])
assert str(root) == os.environ['XDG_RUNTIME_DIR'] == os.environ['PIPEWIRE_RUNTIME_DIR'] == os.environ['HOME']
audio = 'org.thinksmart.Audio1'
wake = 'org.thinksmart.Wake1'
path = '/org/thinksmart/Wake1'
bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
ctx = GLib.MainContext.default()
events = []
errors = []


def until(predicate, timeout=5):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        while ctx.pending():
            ctx.iteration(False)
        if errors:
            raise AssertionError(('source writer failed', errors))
        if predicate():
            return
        time.sleep(.01)
    raise AssertionError((events, state(), sp.check_output(['pw-link', '-l'], text=True)))


def state():
    return bus.call_sync(wake, path, wake, 'GetStatus', None, GLib.VariantType('(a{sv})'),
                         Gio.DBusCallFlags.NONE, 2000, None).unpack()[0]


def state_of(method):
    reply = bus.call_sync(wake, path, wake, method, None, GLib.VariantType('(a{sv})'),
                          Gio.DBusCallFlags.NONE, 2000, None)
    return reply.unpack()[0]


def start(*args, **kwargs):
    child = sp.Popen(args, **kwargs)
    def stop():
        if child.poll() is None:
            child.terminate()
            try:
                child.wait(2)
            except sp.TimeoutExpired:
                child.kill()
                child.wait()
    stack.callback(stop)
    return child


def enroll_evidence(child):
    if child.stdout is None:
        return ''
    fd = child.stdout.fileno()
    os.set_blocking(fd, False)
    try:
        return os.read(fd, 65536).decode(errors='replace')
    except BlockingIOError:
        return ''


def on_method(conn, sender, object_path, interface, method, args, invocation):
    status = {key: GLib.Variant('b', True) for key in ('Healthy', 'EnhancementEnabled', 'AecEnabled',
                                                       'CaptureActive', 'EnhancementActive')}
    invocation.return_value(GLib.Variant('(a{sv})', (status,)))


def on_signal(conn, sender, object_path, interface, signal, params):
    if signal in ('WakeCandidate', 'WakeDetected'):
        events.append((signal, params.unpack()[0]))


ctl = out / 'thinksmart-wakectl'
def approve(*versions):
    path = Path(os.environ['XDG_RUNTIME_DIR']) / 'thinksmart-wakeword.approved'
    path.write_text(''.join(v + '\n' for v in versions))
    path.chmod(0o644)
    return path


def restage(src, dst, mutate):
    import shutil
    shutil.copytree(src, dst)
    manifest = dst / 'manifest.json'
    info = json.loads(manifest.read_text())
    mutate(info, dst)
    encoded = json.dumps(info, sort_keys=True, separators=(',', ':'), allow_nan=False).encode('utf-8') + b'\n'
    manifest.write_bytes(encoded)
    final = dst.parent / ('v1-' + hashlib.sha256(encoded).hexdigest())
    assert not final.exists() and not final.is_symlink()
    dst.rename(final)
    return final


def flip_second_float(bin_path):
    raw = bytearray(bin_path.read_bytes())
    value = int.from_bytes(raw[4:8], 'little')
    assert value & 1 == 0, 'second weight must be even before the flip'
    raw[4:8] = (value ^ 1).to_bytes(4, 'little')
    bin_path.write_bytes(bytes(raw))
    bin_path.chmod(0o644)
    return hashlib.sha256(bytes(raw)).hexdigest()

with ExitStack() as stack:
    xml = Gio.DBusNodeInfo.new_for_xml(f'<node><interface name="{audio}"><method name="GetStatus">'
                                      '<arg type="a{sv}" direction="out"/></method></interface></node>')
    bus.register_object('/org/thinksmart/Audio1', xml.interfaces[0], on_method)
    Gio.bus_own_name_on_connection(bus, audio, Gio.BusNameOwnerFlags.NONE, None, None)
    bus.signal_subscribe(wake, wake, None, path, None, Gio.DBusSignalFlags.NONE, on_signal)
    clock = root / 'pipewire/pipewire.conf.d/90-clock.conf'
    clock.parent.mkdir(parents=True, exist_ok=True)
    clock.write_text('context.properties = {\n'
                     '    default.clock.rate = 16000\n'
                     '    default.clock.allowed-rates = [ 16000 ]\n'
                     '    default.clock.quantum = 320\n'
                     '    default.clock.min-quantum = 320\n'
                     '    default.clock.max-quantum = 320\n'
                     '    clock.power-of-two-quantum = false\n'
                     '}\n')
    start('pipewire')
    until((root / 'pipewire-0').exists)
    start('wireplumber', '-p', 'policy')
    source = start('pw-cat', '--playback', '--target=0', '--raw', '--rate=16000', '--channels=1', '--format=s16',
                   '--latency=20ms', '--properties={ node.name=thinksmart.aec.source media.class=Audio/Source node.virtual=true }',
                   '-', stdin=sp.PIPE, bufsize=0)
    frames = queue.Queue()
    silence = bytes(640)
    stop_source = threading.Event()
    source_fd = source.stdin.fileno()

    def source_writer():
        try:
            while not stop_source.is_set():
                try:
                    payload, done = frames.get_nowait()
                except queue.Empty:
                    payload, done = silence, None
                pos = 0
                while pos < len(payload):
                    if stop_source.is_set():
                        return
                    written = os.write(source_fd, payload[pos:pos + 640])
                    if written <= 0:
                        raise RuntimeError('short write on synthetic source')
                    pos += written
                if done is not None:
                    done.set()
        except OSError as error:
            if not stop_source.is_set():
                errors.append(error)
        except Exception as error:
            errors.append(error)

    writer_thread = threading.Thread(target=source_writer, daemon=True)
    writer_thread.start()

    def shutdown_source():
        stop_source.set()
        if source.poll() is None:
            source.terminate()
            try:
                source.wait(2)
            except sp.TimeoutExpired:
                source.kill()
                source.wait()
        writer_thread.join(3)

    stack.callback(shutdown_source)

    def play(segment):
        done = threading.Event()
        frames.put((segment, done))
        until(done.is_set)
    current = root / 'current'
    current.symlink_to(models.resolve())
    daemon_child = start(out / 'thinksmart-wakeword-test', root / 'private/wakeword.json', current)
    until(lambda: sp.run(['busctl', '--user', 'status', wake], capture_output=True).returncode == 0)
    sp.run([ctl, 'enable'], check=True, stdout=sp.DEVNULL)
    until(lambda: state()['Blocks'] >= 4)
    before = state()
    assert before['Samples'] % 320 == 0, before['Samples']
    assert before['Listening'] and not events and not before['SpeakerCalls'], before
    data = pcm.read_bytes()
    assert len(data) == 51040
    phrase = data + bytes(32160)
    assert len(phrase) % 640 == 0
    play(phrase)
    until(lambda: state()['Blocks'] >= before['Blocks'] + 210)
    until(lambda: len(events) >= 2)
    assert [name for name, _ in events] == ['WakeCandidate', 'WakeDetected'], events
    candidate, final = (fields for _, fields in events)
    assert candidate['event_id'] and candidate['event_id'] == final['event_id']
    assert candidate['keyword'] == final['keyword'] == 'xiaohong'
    assert candidate['stream_generation'] == final['stream_generation'] == before['StreamGeneration']
    assert final['accepted'] and final['status'] == 'unknown' and 'speaker_id' not in final
    assert 'speaker_score' not in final and 'second_score' not in final, final
    after = state()
    assert not after['SpeakerCalls'] and after['Dropped'] == before['Dropped'], (before, after)
    assert after['KwsSamples'] > before['KwsSamples'], (before, after)
    assert after['KwsShortRuns'] > before['KwsShortRuns'], (before, after)
    assert after['Deduplicated'] == before['Deduplicated'], (before, after)
    assert after['KwsThreeFrameRuns'] == 0, (before, after)
    print('Wake1 synthetic event pair passed')
    if os.environ.get('WAKE_WORDS'):
        ctl_bin = out / 'thinksmart-wakectl'
        caps = state_of('GetCapabilities')
        assert caps.get('KeywordLabels', {}).get('xiaohong') == '小红小红', caps
        assert 'CanImportKeyword' in caps and 'xiaohong' in caps['Keywords'], caps
        words = Path(os.environ['WAKE_WORDS'])
        imported = {}
        for package_path in sorted(words.glob('*.tswake')):
            reply = bus.call_sync(wake, path, wake, 'ImportKeyword',
                                  GLib.Variant('(ay)', (package_path.read_bytes(),)), GLib.VariantType('(a{sv})'),
                                  Gio.DBusCallFlags.NONE, 5000, None).unpack()[0]
            assert reply['Label'] == package_path.stem, reply
            assert reply['Keyword'].startswith('kw-'), reply
            imported[package_path.stem] = reply['Keyword']
        assert len(imported) == 2, imported
        caps = state_of('GetCapabilities')
        for name, keyword_id in imported.items():
            assert keyword_id in caps['Keywords'], caps['Keywords']
            assert caps['KeywordLabels'][keyword_id] == name, caps['KeywordLabels']
        assert state_of('GetConfig')['keyword'] == 'xiaohong'
        fixtures = Path(os.environ['WAKE_FIXTURES'])
        for name, keyword_id in imported.items():
            sp.run([ctl_bin, 'set', 'keyword=' + keyword_id], check=True, stdout=sp.DEVNULL)
            assert state_of('GetConfig')['keyword'] == keyword_id
            until(lambda: state_of('GetStatus')['ModelAvailable'] and state_of('GetStatus')['Healthy'])
            sample = fixtures / ('ma.s16' if name == '小马小马' else 'yang.s16')
            events.clear()
            play(sample.read_bytes() + bytes(32160))
            until(lambda: len(events) >= 2)
            assert [kind for kind, _ in events] == ['WakeCandidate', 'WakeDetected'], events
            candidate, final = (fields for _, fields in events)
            assert candidate['keyword'] == final['keyword'] == keyword_id, events
            assert candidate['event_id'] == final['event_id'], events
            assert final['accepted'] and final['status'] == 'unknown', final
            assert state_of('GetStatus')['ModelVersion'].startswith('ts-'), state_of('GetStatus')
            assert not state_of('GetCapabilities')['SpeakerAvailable'], 'custom word must not advertise speakers'
            enroll = sp.run([ctl_bin, 'enroll', 'dad', 'Dad', '--keyword', keyword_id],
                            capture_output=True, text=True)
            assert enroll.returncode != 0, enroll
            print('Wake1 custom keyword event and speaker policy passed for', name)
            events.clear()
        sp.run([ctl_bin, 'set', 'keyword=xiaohong'], check=True, stdout=sp.DEVNULL)
        assert state_of('GetConfig')['keyword'] == 'xiaohong'
        rejected = sp.run([ctl_bin, 'set', 'keyword=kw-0000000000000000000000'], capture_output=True, text=True)
        assert rejected.returncode != 0 and 'unsupported keyword' in rejected.stderr, rejected
        broken = sp.run([ctl_bin, 'import', str(Path(__file__).resolve().parent / 'missing.tswake')],
                        capture_output=True, text=True)
        assert broken.returncode != 0, broken
        tampered = root / 'tampered.tswake'
        first = sorted(words.glob('*.tswake'))[0].read_bytes()
        tampered.write_bytes(first[:-1] + bytes([first[-1] ^ 0xFF]))
        tampered.chmod(0o600)
        failed = sp.run([ctl_bin, 'import', str(tampered)], capture_output=True, text=True)
        assert failed.returncode != 0 and 'digest' in failed.stderr, failed
        print('Wake1 keyword import and switch passed')

        holder = {'child': daemon_child}
        def running():
            return sp.run(['busctl', '--user', 'status', wake], capture_output=True).returncode == 0
        def restart_daemon():
            holder['child'].terminate()
            holder['child'].wait(5)
            until(lambda: not running())
            holder['child'] = start(out / 'thinksmart-wakeword-test', root / 'private/wakeword.json', current)
            until(running)

        ma_id = imported['小马小马']
        sp.run([ctl_bin, 'set', 'keyword=' + ma_id], check=True, stdout=sp.DEVNULL)
        sp.run([ctl_bin, 'reload'], check=True, stdout=sp.DEVNULL)
        assert state_of('GetConfig')['keyword'] == ma_id
        until(lambda: state_of('GetStatus')['Healthy'] and state_of('GetStatus')['ModelAvailable'])
        stored = json.loads((root / 'private/wakeword.json').read_text())
        assert stored['keyword'] == ma_id, stored
        print('Wake1 keyword reload keeps the selected package')

        restart_daemon()
        until(lambda: state_of('GetConfig')['keyword'] == ma_id)
        until(lambda: state_of('GetStatus')['Healthy'] and state_of('GetStatus')['ModelAvailable'])
        print('Wake1 keyword selection survives restart')

        stored_dir = root / 'private/keywords/words' / ma_id
        assert stored_dir.is_dir(), stored_dir
        victim = stored_dir / 'word.tswake'
        body = victim.read_bytes()
        victim.chmod(0o600)
        saved = (root / 'private/wakeword.json').read_bytes()
        victim.write_bytes(body[:-1] + bytes([body[-1] ^ 0xFF]))
        assert sp.run([ctl, 'reload'], capture_output=True).returncode != 0
        assert state()['Listening'] and state()['ActiveKeywords'] == [ma_id]
        assert (root / 'private/wakeword.json').read_bytes() == saved
        restart_daemon()
        until(lambda: state_of('GetConfig')['keyword'] == ma_id)
        status = state_of('GetStatus')
        assert not status['Healthy'] and not status['Listening'], status
        assert status['ModelError'] and not status['ConfigError'] and not status['ActiveKeywords'], status
        assert 'xiaohong' in state_of('GetCapabilities')['Keywords']
        stored = json.loads((root / 'private/wakeword.json').read_text())
        assert stored['keyword'] == ma_id, stored
        print('Wake1 damaged keyword package pauses without switching')

        sp.run([ctl_bin, 'set', 'keyword=xiaohong'], check=True, stdout=sp.DEVNULL)
        until(lambda: state_of('GetConfig')['keyword'] == 'xiaohong')
        until(lambda: state_of('GetStatus')['Healthy'] and state_of('GetStatus')['ModelAvailable'])
        print('Wake1 explicit switch back to the built-in word recovers')
        other = imported['小杨小杨']
        (root / 'private/keywords/words' / other / 'kws.bin').chmod(0o644)
        saved = (root / 'private/wakeword.json').read_bytes()
        assert sp.run([ctl, 'set', 'keyword=' + other], capture_output=True).returncode != 0
        assert state()['ActiveKeywords'] == ['xiaohong'] and state()['Listening']
        assert (root / 'private/wakeword.json').read_bytes() == saved

    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools/wake-train'))
    import package
    lock = json.loads(Path(package.__file__).with_name('m0.lock.json').read_text())
    assert hashlib.sha256(data).hexdigest() == lock['sha256']['export/input.s16']
    calibration = dict(config=dict(models=package.manifest(lock)['sha256'], threshold_percent=65, confirm_ms=40,
                                   dedup_ms=1200, keyword='xiaohong', anchor='first_threshold_frame_end'),
                       offsets_ms=dict(off=15))
    baseline_version = state()['ModelVersion']
    staged_source = package.build(pcm.parent, root / 'synthetic-retuned', calibration, speaker=True)

    def retune(info, directory):
        info['kws']['threshold'] = 0.66
        info['sha256']['kws.bin'] = flip_second_float(directory / 'kws.bin')

    staged = restage(staged_source, root / 'synthetic-only', retune)

    approve('v1-' + '0' * 64)
    current.unlink()
    current.symlink_to(staged)
    assert sp.run([ctl, 'reload'], capture_output=True).returncode != 0
    assert state()['ModelVersion'] == baseline_version and state()['Listening'], state()
    approve(baseline_version)
    assert sp.run([ctl, 'reload'], capture_output=True).returncode != 0
    assert state()['ModelVersion'] == baseline_version
    print('Wake1 unapproved package is refused and the running model stays')

    approve(staged.name)
    assert state()['ModelVersion'] == baseline_version
    sp.run([ctl, 'reload'], check=True, stdout=sp.DEVNULL)
    assert state()['ModelVersion'] == staged.name
    assert not state()['Calibrated'] and not state()['SpeakerAvailable'], state()
    sp.run([ctl, 'set', 'threshold=0.66'], check=True, stdout=sp.DEVNULL)
    assert state()['Calibrated'] and state()['SpeakerAvailable'], state()
    sp.run([ctl, 'set', 'threshold=0.65'], check=True, stdout=sp.DEVNULL)
    assert not state()['Calibrated'] and not state()['SpeakerAvailable'], state()
    sp.run([ctl, 'set', 'threshold=0.66'], check=True, stdout=sp.DEVNULL)
    assert state()['Calibrated'] and state()['SpeakerAvailable'], state()
    print('Wake1 approved package runs on its own calibration')

    optimized = package.build(pcm.parent, root / 'synthetic-optimized', calibration, speaker=True, conv2d=True)
    assert optimized.name != staged.name
    assert (optimized / 'campplus.bin').read_bytes() == (staged_source / 'campplus.bin').read_bytes()
    approve(staged.name)
    current.unlink()
    current.symlink_to(optimized)
    assert sp.run([ctl, 'reload'], capture_output=True).returncode != 0
    assert state()['ModelVersion'] == staged.name
    current.unlink()
    current.symlink_to(staged)
    sp.run([ctl, 'reload'], check=True, stdout=sp.DEVNULL)
    assert state()['ModelVersion'] == staged.name
    print('Wake1 optimized package needs its own approval')

    current.unlink()
    current.symlink_to(optimized)
    approve(staged.name, optimized.name)
    sp.run([ctl, 'reload'], check=True, stdout=sp.DEVNULL)
    assert state()['ModelVersion'] == optimized.name
    sp.run([ctl, 'set', 'threshold=0.65'], check=True, stdout=sp.DEVNULL)
    assert state()['SpeakerAvailable'] and state()['Calibrated'], state()
    print('Wake1 optimized speaker package reload passed')
    bad_param = optimized / 'campplus.param'
    original_param = bad_param.read_bytes()
    bad_param.write_bytes(original_param + b' ')
    try:
        result = sp.run([ctl, 'reload'], capture_output=True, text=True)
        assert result.returncode != 0, result.stdout
    finally:
        bad_param.write_bytes(original_param)
    assert state()['ModelVersion'] == optimized.name and state()['SpeakerAvailable']
    print('Wake1 temporary speaker package reload passed')
    if os.environ.get('WAKE_WORDS'):
        import struct
        import zlib
        cfg = root / 'private/wakeword.json'
        cfg.write_text(json.dumps(dict(json.loads(cfg.read_text()), speaker_mode='on', reject_unknown_wake=True)))
        legacy = (b'TSVVD1' + struct.pack('<II', 2, 1) + struct.pack('<I', 3) + b'old' +
                  struct.pack('<II', 0, 0))
        speakers_file = cfg.parent / 'speakers.bin'
        speakers_file.write_bytes(legacy + struct.pack('<I', zlib.crc32(legacy) & 0xFFFFFFFF))
        speakers_file.chmod(0o600)
        restart_daemon()
        assert state_of('GetConfig')['reject_unknown_wake']
        assert not state()['Listening'] and state()['SpeakerAvailable'] and not state()['ConfigError']
        assert 'enrolled speaker' in state()['LastError']
        assert state()['SpeakerReenrollRequired'], state()
        backups = sorted(cfg.parent.glob('speakers.bin.incompatible.*'))
        assert len(backups) == 1, backups
        assert backups[0].read_bytes()[:len(legacy)] == legacy
        print('Wake1 incompatible voiceprints are set aside and re-enrollment is required')
        sp.run([ctl, 'set', 'reject_unknown_wake=false'], check=True, stdout=sp.DEVNULL)
        until(lambda: state()['Listening'])
        assert not json.loads(cfg.read_text())['reject_unknown_wake']
        assert sp.run([ctl, 'set', 'reject_unknown_wake=true'], capture_output=True).returncode != 0
        print('Wake1 explicit release without templates restores listening')
    events.clear()
    until(lambda: state()['Listening'])
    sp.run([ctl, 'set', 'speaker_mode=on', 'speaker_preload=true'], check=True, stdout=sp.DEVNULL)
    saved = (root / 'private/wakeword.json').read_bytes()
    rejected = sp.run([ctl, 'set', 'dedup_ms=1210'], capture_output=True, text=True)
    assert rejected.returncode != 0 and 'speaker calibration requires threshold=0.65' in rejected.stderr, rejected
    assert (root / 'private/wakeword.json').read_bytes() == saved
    assert json.loads((root / 'private/wakeword.json').read_text())['dedup_ms'] == 1200
    print('Wake1 dedup away from the packaged baseline is refused while the speaker runs')
    temp = start(ctl, 'enroll', 'temp', 'Temp', '--samples', '5', stdout=sp.PIPE, text=True)
    until(lambda: state()['Enrolling'])
    temp.terminate()
    temp.wait(2)
    until(lambda: not state()['Enrolling'])
    temp2 = start(ctl, 'enroll', 'temp', 'Temp', '--samples', '5', stdout=sp.PIPE, text=True)
    until(lambda: state()['Enrolling'])
    sp.run([ctl, 'disable'], check=True, stdout=sp.DEVNULL)
    until(lambda: temp2.poll() is not None)
    assert temp2.returncode != 0, temp2.stdout.read()
    until(lambda: not state()['Enrolling'])
    sp.run([ctl, 'enable'], check=True, stdout=sp.DEVNULL)
    until(lambda: state()['Listening'])
    assert state()['SpeakerCount'] == 0 and 'Temp' not in sp.check_output([ctl, 'speakers', 'list'], text=True)
    enroll = start(ctl, 'enroll', 'test', 'Test', '--samples', '5', stdout=sp.PIPE, text=True)
    until(lambda: state()['Enrolling'])
    enrolled_state = state()
    assert enrolled_state['Samples'] % 320 == 0, enrolled_state['Samples']
    try:
        bus.call_sync(wake, path, wake, 'CancelEnroll', None, None, Gio.DBusCallFlags.NONE, 2000, None)
    except GLib.Error as error:
        assert 'owner' in str(error).lower(), error
    else:
        raise AssertionError('foreign cancellation succeeded')
    for index in range(5):
        play(phrase)
        try:
            until(lambda: state()['SpeakerCalls'] == index + 1)
        except AssertionError:
            print('enroll CLI progress:', repr(enroll_evidence(enroll)), flush=True)
            raise
        if index < 4:
            until(lambda: state()['EnrollAccepted'] == index + 1)
    until(lambda: enroll.poll() is not None)
    assert enroll.returncode == 0, enroll.stdout.read()
    assert not events and not state()['Enrolling'] and state()['SpeakerCount'] == 1, (events, state())
    assert 'Test' in sp.check_output([ctl, 'speakers', 'list'], text=True)
    assert not state()['SpeakerReenrollRequired'], state()
    sp.run([ctl, 'set', 'reject_unknown_wake=true'], check=True, stdout=sp.DEVNULL)
    until(lambda: state()['Listening'])
    play(phrase)
    until(lambda: len(events) >= 2)
    assert [signal for signal, _ in events] == ['WakeCandidate', 'WakeDetected'], events
    candidate, final = (fields for _, fields in events)
    assert final['event_id'] == candidate['event_id'] and final['event_id'] != ''
    assert final['status'] == 'matched' and final['accepted'] and final['speaker_id'] == 'test', final
    assert state()['SpeakerCalls'] == 6
    final_state = state()
    assert final_state['StreamGeneration'] == enrolled_state['StreamGeneration'], (enrolled_state, final_state)
    assert final_state['Dropped'] == enrolled_state['Dropped'], (enrolled_state, final_state)
    assert sp.run([ctl, 'speakers', 'delete', 'test'], capture_output=True).returncode != 0
    sp.run([ctl, 'set', 'reject_unknown_wake=false'], check=True, stdout=sp.DEVNULL)
    sp.run([ctl, 'speakers', 'delete', 'test'], check=True, stdout=sp.DEVNULL)
    assert state()['SpeakerCount'] == 0
    print('Wake1 synthetic enrollment and single speaker invocation passed')
