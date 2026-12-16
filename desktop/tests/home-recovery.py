# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the real Home script with private executables and no desktop access."""
from pathlib import Path
import subprocess
import tempfile
import unittest
import sys

home = (Path(sys.argv.pop(1)) if len(sys.argv) > 1 else
        Path(__file__).resolve().parents[2] / 'image/desktop-rootfs/usr/local/sbin/thinksmart-home.sh')


class Home(unittest.TestCase):
    def test_routes(self):
        for start, shell, rofi, route in [
            (0, 0, False, ['systemctl', 'thinksmart-shell']),
            (0, 0, True, ['systemctl', 'thinksmart-shell']),
            (1, 0, True, ['systemctl', 'foot']),
            (0, 1, False, ['systemctl', 'thinksmart-shell', 'foot']),
            (0, None, False, ['foot']),
            (0, None, True, ['rofi']),
        ]:
            with self.subTest(route=route), tempfile.TemporaryDirectory() as work:
                root = Path(work)
                script = home.read_text().replace('/usr/local/bin/thinksmart-shell', str(root / 'thinksmart-shell'))
                for name, result in [('systemctl', start), ('thinksmart-shell', shell),
                                     ('foot', 0), ('rofi', 0 if rofi else None)]:
                    if result is None:
                        continue
                    exe = root / name
                    exe.write_text(f'''#!/bin/sh
echo "{name} $*"
exit {result}
''')
                    exe.chmod(0o755)
                lines = subprocess.check_output(['/bin/sh', '-eu'], input=script, text=True,
                                                env={'PATH': work}, timeout=3).splitlines()
                self.assertEqual([line.split()[0] for line in lines], route)
                if 'thinksmart-shell' in route:
                    self.assertIn('thinksmart-shell show-apps', lines)
                if 'systemctl' in route:
                    self.assertIn('systemctl --user start thinksmart-shell.service', lines)


if __name__ == '__main__':
    unittest.main()
