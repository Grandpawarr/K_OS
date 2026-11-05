#!/usr/bin/env python3
"""Portable launcher checks; never use the user's images or installed Bochs."""
import importlib.util
import io
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location('kos_dev', ROOT / 'scripts/dev.py')
dev = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dev)


class PortableTest(unittest.TestCase):
    def test_platform_toolchains_and_overrides(self):
        with patch.dict(os.environ, {}, clear=True), patch.object(dev, 'is_fedora', return_value=False):
            for platform, prefix in [('darwin', 'x86_64-elf-'), ('linux', 'i686-linux-gnu-')]:
                with self.subTest(platform=platform), patch.object(dev.sys, 'platform', platform):
                    self.assertEqual(dev.toolchain(), {'CC': prefix + 'gcc', 'LD': prefix + 'ld'})
            with patch.dict(os.environ, {'CC': 'custom-gcc', 'LD': 'custom-ld'}):
                self.assertEqual(dev.toolchain(), {'CC': 'custom-gcc', 'LD': 'custom-ld'})

    def test_fedora_cross_toolchain(self):
        with patch.dict(os.environ, {}, clear=True), \
             patch.object(dev.sys, 'platform', 'linux'), \
             patch.object(dev.Path, 'is_file', return_value=True):
            self.assertTrue(dev.is_fedora())
            self.assertEqual(dev.toolchain(), {'CC': 'x86_64-linux-gnu-gcc',
                                               'LD': 'x86_64-linux-gnu-ld'})
            with patch.dict(os.environ, {'CC': 'my-gcc', 'LD': 'my-ld'}):
                self.assertEqual(dev.toolchain(), {'CC': 'my-gcc', 'LD': 'my-ld'})

    def test_fedora_prefers_debugger_binary_and_falls_back(self):
        with patch.object(dev, 'is_fedora', return_value=True):
            with patch.object(dev.shutil, 'which', return_value='/usr/bin/bochs-debugger'):
                self.assertEqual(dev.bochs_command(), 'bochs-debugger')
                result = subprocess.CompletedProcess([], 0, '-rc filename', '')
                with patch.object(dev.subprocess, 'run', return_value=result) as run:
                    dev.bochs_info()
                    self.assertEqual(run.call_args.args[0][0], 'bochs-debugger')
            with patch.object(dev.shutil, 'which', return_value=None):
                self.assertEqual(dev.bochs_command(), 'bochs')
        with patch.object(dev, 'is_fedora', return_value=False):
            self.assertEqual(dev.bochs_command(), 'bochs')

    def test_missing_tool_has_install_instructions(self):
        with patch.object(dev.shutil, 'which', return_value=None):
            with self.assertRaisesRegex(RuntimeError, '找不到工具'):
                dev.check_tools()

    def test_missing_qemu_only_blocks_test_mode(self):
        def which(command):
            return None if command == 'qemu-system-i386' else '/usr/bin/' + command
        with patch.object(dev.shutil, 'which', side_effect=which), \
             patch.object(dev, 'bochs_command', return_value='bochs'):
            dev.check_tools()
            with self.assertRaisesRegex(RuntimeError, 'qemu-system-i386'):
                dev.check_tools(test=True)
            with patch.object(dev.sys, 'argv', ['dev.py', 'check']), \
                 patch.object(dev, 'probe_elf32'), patch.object(dev, 'bochs_info'), \
                 patch.object(dev, 'check_libraries'), patch.object(dev, 'bios_files'), \
                 patch.object(dev.subprocess, 'run') as run, \
                 patch('sys.stdout', new_callable=io.StringIO) as output:
                dev.main()
                self.assertIn('不影響 Bochs', output.getvalue())
                self.assertNotIn('qemu-system-i386', [call.args[0][0] for call in run.call_args_list])

    def test_bochs_debugger_versions(self):
        for help_text, expected in [('-rc filename', []), ('-debugger start\n-rc filename', ['-debugger'])]:
            result = subprocess.CompletedProcess([], 0, help_text, '')
            with patch.object(dev.subprocess, 'run', return_value=result):
                self.assertEqual(dev.bochs_info(), expected)
        result = subprocess.CompletedProcess([], 0, 'no debugger support', '')
        with patch.object(dev.subprocess, 'run', return_value=result):
            with self.assertRaisesRegex(RuntimeError, 'debugger'):
                dev.bochs_info()

    def test_probe_rejects_non_elf32_output(self):
        def fake_run(command, **kwargs):
            Path(command[command.index('-o') + 1]).write_bytes(b'not an ELF file')
        with patch.object(dev.subprocess, 'run', side_effect=fake_run):
            with self.assertRaisesRegex(RuntimeError, 'ELF32'):
                dev.probe_elf32({'CC': 'gcc', 'LD': 'ld'})

    def test_configure_creates_missing_images_and_preserves_existing_without_build(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(dev, 'ROOT', Path(tmp)), \
             patch.object(dev.sys, 'argv', ['dev.py', 'configure']), \
             patch.object(dev, 'bios_files', return_value=(Path('/bios'), Path('/vga'))), \
             patch.object(dev.subprocess, 'run') as run:
            dev.main()
            root = Path(tmp)
            config = root / 'bochs-2.8/.bochsrc'
            self.assertTrue(config.is_file())
            boot, data = [root / 'bochs-2.8' / name for name in ['60mb.img', '80mb.img']]
            self.assertGreaterEqual(boot.stat().st_size, 104960)
            with data.open('rb') as image:
                self.assertEqual(image.read(512)[510:], b'\x55\xaa')
            boot.write_bytes(b'existing boot')
            data.write_bytes(b'existing data')
            dev.main()
            self.assertEqual(boot.read_bytes(), b'existing boot')
            self.assertEqual(data.read_bytes(), b'existing data')
            boot.unlink()
            dev.main()
            self.assertGreaterEqual(boot.stat().st_size, 104960)
            self.assertEqual(data.read_bytes(), b'existing data')
            self.assertFalse((root / 'code/build').exists())
            original_config = config.read_bytes()
            with patch.object(dev.sys, 'argv', ['dev.py', 'configure', '--headless']):
                dev.main()
            self.assertIn('display_library: nogui', (root / 'bochs-2.8/.bochsrc-headless').read_text())
            self.assertEqual(config.read_bytes(), original_config)
            self.assertFalse((root / '.runtime/bochsrc').exists())
            run.assert_not_called()

    def test_run_uses_config_in_bochs_directory(self):
        for mode, filename in [([], '.bochsrc'), (['--headless'], '.bochsrc-headless')]:
            with self.subTest(mode=mode), tempfile.TemporaryDirectory(prefix='kos launch ') as tmp, \
                 patch.object(dev, 'ROOT', Path(tmp)), \
                 patch.object(dev.sys, 'argv', ['dev.py', 'run', *mode]), \
                 patch.dict(os.environ, {'DISPLAY': ':0'}), \
                 patch.object(dev, 'bochs_command', return_value='bochs'), \
                 patch.object(dev, 'bochs_info', return_value=[]), \
                 patch.object(dev.subprocess, 'Popen') as popen:
                disk = Path(tmp) / 'bochs-2.8'
                disk.mkdir()
                config = disk / filename
                config.touch()
                for name in ['60mb.img', '80mb.img']:
                    (disk / name).touch()
                popen.return_value.wait.return_value = 0
                dev.main()
                popen.assert_called_once_with(['bochs', '-q', '-f', str(config)],
                                              cwd=Path(tmp) / '.runtime')

    def test_missing_linux_library_is_reported(self):
        result = subprocess.CompletedProcess([], 0, 'libX11.so => not found', '')
        with patch.object(dev.sys, 'platform', 'linux'), \
             patch.object(dev.shutil, 'which', return_value='/usr/bin/bochs'), \
             patch.object(dev.Path, 'glob', return_value=[]), \
             patch.object(dev.subprocess, 'run', return_value=result):
            with self.assertRaisesRegex(RuntimeError, '缺少動態函式庫'):
                dev.check_libraries()

    def test_new_images_and_preserve_existing_data(self):
        with tempfile.TemporaryDirectory(prefix='kos images ') as tmp:
            directory = Path(tmp)
            dev.create_images(directory)
            for name in ['60mb.img', '80mb.img']:
                self.assertEqual((directory / name).stat().st_size % (16 * 63 * 512), 0)
            with (directory / '80mb.img').open('rb') as image:
                mbr = image.read(512)
            self.assertEqual(mbr[510:], b'\x55\xaa')
            entry = struct.unpack_from('<B3sB3sII', mbr, 446)
            self.assertEqual((entry[2], entry[4]), (0x83, 2048))
            self.assertEqual((entry[4] + entry[5]) * 512, (directory / '80mb.img').stat().st_size)
            # Existing content must survive subsequent initialization calls, even if small.
            (directory / '60mb.img').write_bytes(b'existing boot')
            (directory / '80mb.img').write_bytes(b'existing filesystem')
            dev.create_images(directory)
            self.assertEqual((directory / '60mb.img').read_bytes(), b'existing boot')
            self.assertEqual((directory / '80mb.img').read_bytes(), b'existing filesystem')

    def test_directory_is_not_overwritten_as_image(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            (directory / '60mb.img').mkdir()
            with self.assertRaisesRegex(RuntimeError, '不是檔案'):
                dev.create_images(directory)

    def test_configs_use_host_bios_and_no_legacy_options(self):
        with tempfile.TemporaryDirectory(prefix='kos config ') as tmp:
            root = Path(tmp).resolve()
            share = root / 'share'
            share.mkdir()
            bios = share / 'BIOS-bochs-latest'
            vga = share / 'VGABIOS-lgpl-latest.bin'
            bios.touch()
            vga.touch()
            with patch.dict(os.environ, {'BXSHARE': str(share)}, clear=True), \
                 patch.object(dev.shutil, 'which', return_value=str(root / 'bin/bochs')):
                self.assertEqual(dev.bios_files(), (bios, vga))
                for platform, headless, display in [('linux', False, 'x'),
                                                   ('darwin', False, 'sdl2'),
                                                   ('darwin', True, 'nogui')]:
                    with patch.object(dev, 'ROOT', root), patch.object(dev.sys, 'platform', platform):
                        config = root / 'bochsrc'
                        dev.write_config(config, headless)
                        text = config.read_text()
                        self.assertIn(f'display_library: {display}', text)
                        self.assertIn(f'file="{vga}"', text)
                        self.assertNotIn('debugger_log', text)
                        self.assertNotIn('sound:', text)
                        self.assertIn(f'log: "{root / "bochs.log"}"', text)


if __name__ == '__main__':
    unittest.main()
