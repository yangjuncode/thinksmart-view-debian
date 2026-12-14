# SPDX-License-Identifier: GPL-3.0-or-later
import re
import sys
from pathlib import Path


def verify(root, password, wifi, keys):
    version = (root / 'etc/thinksmart-version').read_text().splitlines()

    def expected(label, requested):
        prefix = f'preseeded {label}: '
        values = [line[len(prefix):] for line in version if line.startswith(prefix)]
        if len(values) != 1 or values[0] not in ('yes', 'no') or requested not in ('auto', values[0]):
            raise ValueError(f'unexpected {label} declaration')
        return values[0] == 'yes'

    preseed = expected('root password', password)
    fields = [line.split(':')[1] for line in (root / 'etc/shadow').read_text().splitlines() if line.startswith('root:')]
    if len(fields) != 1:
        raise ValueError('missing or duplicate root account')
    if preseed:
        if not re.fullmatch(r'\$[^$:]+(?:\$[^$:]+){2,}', fields[0]):
            raise ValueError('expected an unlocked root password hash')
    elif fields[0] not in ('!', '!*', '*', '!!'):
        raise ValueError('expected a locked root account without a hash')

    auth = root / 'root/.ssh/authorized_keys'
    if expected('ssh authorized keys', keys):
        if auth.is_symlink() or auth.stat().st_mode & 0o777 != 0o600 or not re.search(rb'^ssh-', auth.read_bytes(), re.M):
            raise ValueError('invalid authorized keys or permissions')
    elif auth.exists() or auth.is_symlink():
        raise ValueError('unexpected authorized keys')

    profile = root / 'etc/NetworkManager/system-connections/wifi.nmconnection'
    profiles = []
    for prefix in ('etc', 'run', 'usr/lib'):
        directory = root / prefix / 'NetworkManager/system-connections'
        if directory.is_symlink():
            raise ValueError('unexpected connection directory link')
        if directory.exists():
            profiles.extend(directory.iterdir())
    if expected('Wi-Fi profile', wifi):
        if profiles != [profile] or profile.is_symlink() or not profile.is_file():
            raise ValueError('expected exactly one Wi-Fi profile')
        info = profile.stat()
        if info.st_uid or info.st_mode & 0o777 != 0o600:
            raise ValueError('invalid Wi-Fi profile permissions')
        data = profile.read_bytes()
        if not all(re.search(pattern, data, re.M) for pattern in (rb'^ssid=.', rb'^psk=.', rb'^autoconnect-retries=0$')):
            raise ValueError('invalid Wi-Fi profile')
    elif profiles:
        raise ValueError('unexpected NetworkManager profile')

    service = 'thinksmart-usbsetup.service'
    for prefix in ('etc', 'run', 'usr/local/lib', 'usr/lib'):
        directory = root / prefix / 'systemd/system'
        for entry in directory.rglob('*'):
            if entry.is_symlink():
                if entry.name == service or entry.readlink().name == service:
                    raise ValueError('unexpected USB setup link')
            elif entry.is_file():
                text = entry.read_bytes().replace(b'\\\n', b' ')
                if re.search(rb'(?m)^\s*(?:Wants|Requires|BindsTo|Upholds|OnSuccess|OnFailure|Unit|Service)\s*=.*\bthinksmart-usbsetup\.service\b', text):
                    raise ValueError('unexpected USB setup dependency')

    for entry in (root / 'usr/local').rglob('*'):
        if entry.name == '__pycache__' or entry.suffix in ('.pyc', '.pyo'):
            raise ValueError('unexpected Python bytecode in /usr/local')


if __name__ == '__main__':
    try:
        verify(Path(sys.argv[1]), *sys.argv[2:])
    except (OSError, UnicodeError):
        sys.exit('Cannot read image policy files')
    except ValueError as error:
        sys.exit(str(error))
