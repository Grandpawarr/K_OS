#!/usr/bin/env python3
"""Check gen.sh on disposable images, including failures before any write."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[2] / 'bochs-2.8/gen.sh'


class GenTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='kos gen ')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.disk = self.root / 'bochs-2.8'
        self.out = self.root / 'code/out'
        self.disk.mkdir()
        self.out.mkdir(parents=True)
        shutil.copyfile(SCRIPT, self.disk / 'gen.sh')
        self.image = self.disk / '60mb.img'
        self.image.write_bytes(b'X' * 104960)
        (self.disk / '80mb.img').write_bytes(b'data disk')
        self.binaries = {'mbr.bin': b'M' * 510 + b'\x55\xaa',
                         'loader.bin': b'L' * 1293, 'kernel.bin': b'K' * 50000}
        for name, data in self.binaries.items():
            (self.out / name).write_bytes(data)
        self.original = self.image.read_bytes()

    def run_gen(self, *args):
        return subprocess.run(['sh', str(self.disk / 'gen.sh'), *args], cwd=self.root,
                              capture_output=True, text=True)

    def test_layout_and_unrelated_data(self):
        self.assertEqual(self.run_gen().returncode, 0)
        expected = bytearray(self.original)
        for name, offset in [('mbr.bin', 0), ('loader.bin', 512), ('kernel.bin', 2560)]:
            data = self.binaries[name]
            expected[offset:offset + len(data)] = data
        self.assertEqual(self.image.read_bytes(), expected)
        self.assertEqual((self.disk / '80mb.img').read_bytes(), b'data disk')

    def test_bad_inputs_do_not_write(self):
        for name, size in [('mbr.bin', 511), ('loader.bin', 2049),
                           ('kernel.bin', 102401), ('kernel.bin', 0), ('kernel.bin', None)]:
            with self.subTest(name=name, size=size):
                for file, data in self.binaries.items():
                    (self.out / file).write_bytes(data)
                target = self.out / name
                if size is None:
                    target.unlink()
                else:
                    target.write_bytes(b'!' * size)
                self.assertNotEqual(self.run_gen().returncode, 0)
                self.assertEqual(self.image.read_bytes(), self.original)

    def test_removed_init_option_does_not_create_or_write_images(self):
        self.image.unlink()
        result = self.run_gen('--init')
        self.assertEqual(result.returncode, 2)
        self.assertFalse(self.image.exists())
        self.assertEqual((self.disk / '80mb.img').read_bytes(), b'data disk')

    def test_locked_image_is_not_written(self):
        (self.disk / '60mb.img.lock').touch()
        self.assertNotEqual(self.run_gen().returncode, 0)
        self.assertEqual(self.image.read_bytes(), self.original)

    def test_missing_or_short_image_is_not_created_or_grown(self):
        self.image.unlink()
        self.assertNotEqual(self.run_gen().returncode, 0)
        self.assertFalse(self.image.exists())
        self.image.write_bytes(b'short')
        self.assertNotEqual(self.run_gen().returncode, 0)
        self.assertEqual(self.image.read_bytes(), b'short')


if __name__ == '__main__':
    unittest.main()
