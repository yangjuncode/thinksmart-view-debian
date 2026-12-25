# SPDX-License-Identifier: GPL-3.0-or-later
import json
import os
from pathlib import Path
import stat
import subprocess as sp
import sys
import tempfile
import time
from contextlib import contextmanager


if 'WAKE_PRIVATE_TEST' not in os.environ:
    with tempfile.TemporaryDirectory() as root:
        env = dict(PATH=os.environ['PATH'], XDG_RUNTIME_DIR=root, HOME=root, WAKE_PRIVATE_TEST=root)
        sys.exit(sp.call(['dbus-run-session', '--', sys.executable, *sys.argv], env=env))

root = Path(os.environ['WAKE_PRIVATE_TEST'])
out = Path(sys.argv[1]).resolve()
has_model = len(sys.argv) > 2
model = Path(sys.argv[2]).resolve() if has_model else root / 'absent'
config = root / 'state/wakeword.json'


def ctl(*args, success=True):
    result = sp.run([out / 'thinksmart-wakectl', *args], capture_output=True, text=True, timeout=5)
    assert (result.returncode == 0) == success, (args, result.stderr, result.stdout)
    return result.stdout


@contextmanager
def daemon(directory):
    process = sp.Popen([out / 'thinksmart-wakeword-test', config, directory])
    try:
        for _ in range(100):
            assert process.poll() is None, 'daemon exited'
            if sp.run(['busctl', '--user', 'status', 'org.thinksmart.Wake1'], capture_output=True).returncode == 0:
                break
            time.sleep(.03)
        yield ctl('status')
    finally:
        if process.poll() is None:
            process.terminate()
            assert process.wait(4) == 0


with daemon(root / 'absent') as state:
    assert stat.S_IMODE(config.parent.stat().st_mode) == 0o700
    assert stat.S_IMODE(config.stat().st_mode) == 0o600
    assert json.loads(config.read_text())['enabled'] is False
    assert "'ConfigError': <''>" in state and "'ModelAvailable': <false>" in state, state
    assert "'vad_mode': <'off'>" in ctl('config')
    ctl('enable', success=False)

if has_model:
    current = root / 'current'
    current.symlink_to(model)
    with daemon(current) as state:
        assert "'ModelAvailable': <true>" in state, state
        assert "'Enabled': <true>" in ctl('enable')
        assert "'Listening': <false>" in ctl('status')
        assert "'Parameters'" in ctl('capabilities')
        ctl('set', 'threshold=0.71', 'hold_ms=950')
        saved = config.read_bytes()
        values = json.loads(saved)
        assert values['threshold'] == .71 and values['hold_ms'] == 950
        for args in [('unknown=true',), ('vad_mode=assist',), ('enabled=false', 'threshold=2'),
                     ('threshold=0.55', 'threshold=0.82'), ('reject_unknown_wake=true',)]:
            ctl('set', *args, success=False)
            assert config.read_bytes() == saved and "'Enabled': <true>" in ctl('status')
        config.parent.chmod(0o500)
        try:
            ctl('set', 'hold_ms=1200', success=False)
            assert config.read_bytes() == saved and "'hold_ms': <int64 950>" in ctl('config')
        finally:
            config.parent.chmod(0o700)
        current.unlink()
        current.symlink_to(root / 'missing')
        ctl('reload', success=False)
        assert "'ModelAvailable': <true>" in ctl('status')
        current.unlink()
        current.symlink_to(model)
        assert "'ModelAvailable': <true>" in ctl('reload')
    with daemon(model) as state:
        assert "'Enabled': <true>" in state
        assert "'Enabled': <false>" in ctl('disable')
        assert not json.loads(config.read_text())['enabled']
    legacy = {'enabled': True, 'speaker_mode': 'on'}
    config.write_text(json.dumps(legacy))
    config.chmod(0o600)
    with daemon(model) as state:
        assert "'SpeakerAvailable': <false>" in state, state
        assert "'Enabled': <true>" in state, state
        ctl('disable')
        after = json.loads(config.read_text())
        assert after.pop('enabled') is False, after
        before = dict(legacy)
        before.pop('enabled')
        for key, value in before.items():
            assert after[key] == value, (key, after[key], value)

    strict = {'enabled': True, 'speaker_mode': 'on', 'reject_unknown_wake': True}
    config.write_text(json.dumps(strict))
    config.chmod(0o600)
    with daemon(model) as state:
        assert "'ConfigError': <''>" in state, state
        assert "'reject_unknown_wake': <true>" in ctl('config'), ctl('config')
        assert "'speaker_mode': <'on'>" in ctl('config'), ctl('config')
        assert "'Listening': <false>" in state, state
        assert "'Enabled': <true>" in state, state
        assert json.loads(config.read_text())['speaker_mode'] == 'on'
        print('Wake1 strict configuration stays strict on a cold start without a voice model')
        saved = config.read_bytes()
        for args in [('hold_ms=950',), ('threshold=0.71',), ('speaker_mode=off',), ('reject_unknown_wake=false',)]:
            ctl('set', *args, success=False)
            assert config.read_bytes() == saved, args
        assert "'Listening': <false>" in ctl('status')
        print('Wake1 strict configuration refuses unrelated edits and keeps the file')

        assert "'Enabled': <false>" in ctl('disable')
        assert not json.loads(config.read_text())['enabled']
        ctl('set', 'speaker_mode=off', 'reject_unknown_wake=false')
        stored = json.loads(config.read_text())
        assert stored['speaker_mode'] == 'off' and stored['reject_unknown_wake'] is False, stored
        print('Wake1 explicit strict release is saved even without a voice model')

        ctl('set', 'speaker_mode=on', 'reject_unknown_wake=true', success=False)
        assert json.loads(config.read_text())['reject_unknown_wake'] is False
        assert "'Enabled': <false>" in ctl('status')
        print('Wake1 strict mode cannot be re-armed while the voice model is missing')

        assert "'Enabled': <true>" in ctl('enable')
        assert "'Listening': <false>" in ctl('status')
        ctl('disable')
        assert "'Enabled': <false>" in ctl('disable')

for contents, mode in [('bad json', 0o600), ('{}', 0o644), ('{"enabled":true,"keyword":"invalid"}', 0o600)]:
    config.write_text(contents)
    config.chmod(mode)
    with daemon(root / 'absent') as state:
        assert "'ConfigError': <''>" not in state and "'Listening': <false>" in state, state
        ctl('enable', success=False)
        assert config.read_text() == contents
defaults = sp.run([out / 'thinksmart-wakeword-test', '--print-defaults'], capture_output=True, text=True, timeout=3)
assert defaults.returncode == 0, defaults.stderr
settings = json.loads(defaults.stdout)
assert settings['enabled'] is False, settings
assert settings['vad_mode'] == 'off', settings
assert settings['speaker_mode'] == 'off', settings
assert settings['speaker_preload'] is True, settings
assert settings['reject_unknown_wake'] is False, settings
print('Wake1 --print-defaults reports the off defaults')

verified = sp.run([out / 'thinksmart-wakeword-test', '--verify-package', str(model)], capture_output=True, text=True,
                  timeout=3)
assert verified.returncode != 0, (verified.returncode, verified.stdout, verified.stderr)
assert 'test build' in verified.stderr.lower(), verified.stderr
print('Wake1 --verify-package refuses the test build')

defaults = sp.run([out / 'thinksmart-wakeword', '--print-defaults'], capture_output=True, text=True, timeout=3)
if os.geteuid() != 0:
    assert defaults.returncode == 1, (defaults.returncode, defaults.stdout, defaults.stderr)
    assert 'requires UID 0' in defaults.stderr, defaults.stderr
    print('Wake1 --print-defaults keeps the UID rule in the production build')
else:
    assert defaults.returncode == 0, (defaults.returncode, defaults.stderr)
    assert json.loads(defaults.stdout) == settings, (defaults.stdout, settings)
    if has_model:
        verified = sp.run([out / 'thinksmart-wakeword', '--verify-package', str(model)], capture_output=True,
                          text=True, timeout=3)
        assert verified.returncode == 0, (verified.returncode, verified.stderr)
        assert verified.stdout.strip() == model.name, (verified.stdout, model.name)
    print('Wake1 production build prints the same defaults and verifies the package')

print('Wake1 D-Bus checks passed')
