"""Exercise installer command selection using fake package managers only."""
import shutil
from pathlib import Path
import subprocess
import tempfile
import unittest

INSTALL = Path(__file__).resolve().parents[2] / 'install.sh'


class InstallTest(unittest.TestCase):
    def invoke(self, system, manager, args=(), fail=False, check_code=0):
        with tempfile.TemporaryDirectory(prefix="kos installer ") as tmp:
            root = Path(tmp)
            log = root / 'calls'
            shutil.copyfile(INSTALL, root / 'install.sh')
            (root / 'dirname').symlink_to(shutil.which('dirname'))
            (root / 'check.sh').write_text(
                f'#!/bin/sh\necho check >> "$TEST_LOG"\nexit {check_code}\n')
            for name, body in {
                'uname': f'echo {system}', 'id': 'echo 0',
                manager: f'echo "{manager} $*" >> "$TEST_LOG"\nexit {1 if fail else 0}',
            }.items():
                path = root / name
                path.write_text('#!/bin/sh\n' + body + '\n')
                path.chmod(0o755)
            result = subprocess.run(['/bin/sh', str(root / 'install.sh'), *args],
                                    env={'PATH': str(root), 'TEST_LOG': str(log)},
                                    cwd='/tmp', text=True, capture_output=True)
            return result, log.read_text() if log.exists() else ''

    def test_ubuntu_updates_index_before_install(self):
        result, calls = self.invoke('Linux', 'apt-get')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(calls.endswith('check\n'), calls)
        self.assertTrue(calls.startswith('apt-get update\napt-get install -y '))
        self.assertIn('gcc-i686-linux-gnu', calls)
        self.assertIn('bochs-x', calls)
        self.assertIn('make python3', calls)
        self.assertNotIn('build-essential', calls)

    def test_fedora_installs_cross_tools_and_bios(self):
        result, calls = self.invoke('Linux', 'dnf')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(calls.endswith('check\n'), calls)
        self.assertIn('dnf install -y', calls)
        self.assertIn('gcc-x86_64-linux-gnu', calls)
        self.assertIn('bochs-bios', calls)

    def test_macos_installs_brew_dependencies(self):
        result, calls = self.invoke('Darwin', 'brew')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(calls.endswith('check\n'), calls)
        self.assertIn('brew install python nasm x86_64-elf-gcc bochs qemu', calls)

    def test_check_failure_is_returned_to_caller(self):
        result, calls = self.invoke('Darwin', 'brew', check_code=7)
        self.assertEqual(result.returncode, 7)
        self.assertTrue(calls.endswith('check\n'))

    def test_dry_run_never_calls_package_manager(self):
        for system, manager in [('Linux', 'apt-get'), ('Linux', 'dnf'), ('Darwin', 'brew')]:
            with self.subTest(system=system, manager=manager):
                result, calls = self.invoke(system, manager, ['--dry-run'])
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(calls, '')
                self.assertIn('install', result.stdout)

    def test_install_failure_stops_and_returns_error(self):
        result, calls = self.invoke('Linux', 'apt-get', fail=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(calls, 'apt-get update\n')


if __name__ == '__main__':
    unittest.main()
