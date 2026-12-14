# SPDX-License-Identifier: GPL-3.0-or-later
import runpy
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

base = Path(__file__).parent / 'rootfs/usr/local/sbin'
setup = runpy.run_path(str(base / 'thinksmart-usbsetup'))['connect_wifi'].__globals__


class USB(unittest.TestCase):
    def test_controller(self):
        script = (base / 'thinksmart-usbnet').read_text().split('case ${1:-start}')[0]
        script += '''
G=$PWD
make_identity() { SERIAL=test; }
load_modules() { :; }
first_udc() { test -e controller && echo mock; }
configure_interface() { touch ready; }
start
'''
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'UDC').touch()
            for expected in [75, 75, 0, 0]:
                if not expected:
                    (root / 'controller').touch()
                self.assertEqual(subprocess.run(['bash', '-c', script], cwd=root).returncode, expected)
                self.assertEqual((root / 'ready').exists(), not expected)

    def test_timeout(self):
        marker = 'dummy-marker'
        for exc in [subprocess.TimeoutExpired([marker], 35), FileNotFoundError(marker), OSError(marker)]:
            with patch.object(subprocess, 'run', side_effect=exc):
                ok, text = setup['connect_wifi']('net', marker)
                self.assertFalse(ok)
                self.assertNotIn(marker, text)
        with patch.dict(setup, run_command=Mock(return_value=(124, '', 'timeout')),
                        wifi_scan=lambda force: ([{'active': True, 'ssid': 'net'}], '')):
            self.assertTrue(setup['connect_wifi']('net', marker)[0])

    def test_form(self):
        handler = Mock(path='/connect')
        for name in [' net ', 'net', '中文:\\', 'x' * 32]:
            handler.read_form.return_value = ({'ssid': name, 'password': 'dummy-marker'}, '')
            for rc in [0, 1]:
                with patch.object(subprocess, 'run', return_value=subprocess.CompletedProcess([], rc, 'dummy-marker', 'dummy-marker')) as run, \
                        patch.dict(setup, main_page=lambda **kw: str(kw), wifi_scan=Mock()):
                    setup['Handler'].do_POST(handler)
                    self.assertEqual(run.call_args.args[0][4], name)
                    self.assertNotIn('dummy-marker', handler.send_html.call_args.args[0])
        self.assertFalse(setup['valid_ssid']('中' * 11))

    def test_disconnect(self):
        handler = Mock()
        handler.send_html.side_effect = BrokenPipeError
        stop = Mock()
        with patch.dict(setup, root_password_is_set=lambda: True, mark_setup_done=Mock(), stop_server_soon=stop):
            with self.assertRaises(BrokenPipeError):
                setup['Handler'].handle_complete(handler)
            stop.assert_called_once_with(handler.server)


if __name__ == '__main__':
    unittest.main()
