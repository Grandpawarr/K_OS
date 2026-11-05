#!/usr/bin/env python3
"""Build and boot regression tests on fresh disposable QEMU images only."""
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import struct
import sys
import subprocess
import tempfile
import time

CODE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(CODE.parent / 'scripts'))
from dev import toolchain

CC = toolchain()['CC']
LD = toolchain()['LD']


def boot(work, expected):
    vga = work / 'vga.bin'
    with (work / 'qemu.log').open('w') as log:
        process = subprocess.Popen([
            'qemu-system-i386', '-m', '32M', '-display', 'none',
            '-monitor', 'stdio', '-no-reboot', '-no-shutdown',
            '-drive', f'file={work / "boot.img"},format=raw,index=0',
            '-drive', f'file={work / "data.img"},format=raw,index=1',
        ], stdin=subprocess.PIPE, stdout=log, stderr=log, text=True)
        try:
            screen = ''
            for _ in range(60):
                time.sleep(.5)
                process.stdin.write(f'pmemsave 0xb8000 4000 "{vga}"\n')
                process.stdin.flush()
                time.sleep(.1)
                if not vga.exists():
                    continue
                raw = vga.read_bytes()
                screen = '\n'.join(raw[i:i + 160:2].decode('ascii', errors='replace')
                                   .rstrip() for i in range(0, len(raw), 160))
                if expected in screen:
                    print(screen.strip())
                    return
                if '!!!!!' in screen:
                    break
            raise AssertionError(f'Boot failed or timed out:\n{screen}')
        finally:
            if process.poll() is None:
                process.stdin.write('quit\n')
                process.stdin.flush()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


def install(work):
    layout = work / 'image-layout'
    disk = layout / 'bochs-2.8'
    if not disk.exists():
        disk.mkdir(parents=True)
        (layout / 'code').mkdir()
        (layout / 'code/out').symlink_to(work / 'out', target_is_directory=True)
        (disk / '60mb.img').symlink_to(work / 'boot.img')
    shutil.copyfile(CODE.parent / 'bochs-2.8/gen.sh', disk / 'gen.sh')
    subprocess.run(['sh', str(disk / 'gen.sh')], cwd=work, check=True,
                   stdout=subprocess.DEVNULL)


def main():
    with tempfile.TemporaryDirectory(prefix='kos-smoke-') as tmp:
        work = Path(tmp)
        make = ['make', '-C', str(CODE), 'all', f'CC={CC}', f'LD={LD}',
                f'BUILD_DIR={work / "build"}', f'OUT_DIR={work / "out"}']
        subprocess.run(make, check=True, stdout=subprocess.DEVNULL)
        for name, size in [('boot.img', 60), ('data.img', 80)]:
            with (work / name).open('wb') as image:
                image.truncate(size * 1024 * 1024)
        # Exact bitmap boundary and a small partition with a partial final byte.
        partitions = [(2048, 33285), (40000, 540)]
        mbr = bytearray(512)
        for i, (start, count) in enumerate(partitions):
            struct.pack_into('<B3sB3sII', mbr, 446 + i * 16,
                             0, b'\0' * 3, 0x83, b'\0' * 3, start, count)
        mbr[510:] = b'\x55\xaa'
        with (work / 'data.img').open('r+b') as image:
            image.write(mbr)
        install(work)
        before = hashlib.sha256((work / 'data.img').read_bytes()).digest()
        boot(work, 'test_fs: OK (read only)')
        assert hashlib.sha256((work / 'data.img').read_bytes()).digest() == before

        # Only the temporary build enables destructive tests, never the checkout.
        test_all = work / 'test_all.c'
        test_all.write_text('#include "test.h"\nvoid test_all(void) {\n'
                            'test_regression(); test_fs_format(); test_ide();\n'
                            'test_fs_format(); printk("disk regression: OK\\n"); }\n')
        subprocess.run(shlex.split(CC) + [
            '-c', '-m32', '-std=gnu11', '-ffreestanding', '-fno-pie',
            '-fno-stack-protector', '-nostdinc',
            *[f'-I{CODE / path}' for path in ['lib/inc', 'kernel/inc', 'test/inc']],
            str(test_all), '-o', str(work / 'build' / 'test_all.o'),
        ], check=True)
        # Force relinking temporary targets even with coarse make/file timestamps.
        (work / 'build/test.o').unlink()
        (work / 'out/kernel.bin').unlink()
        subprocess.run(make, check=True, stdout=subprocess.DEVNULL)
        assert b'disk regression: OK' in (work / 'out/kernel.bin').read_bytes()
        install(work)
        boot(work, 'disk regression: OK')
        with (work / 'data.img').open('rb') as image:
            for start, sectors in partitions:
                image.seek((start + 1) * 512)
                sb = struct.unpack('<10I', image.read(40))
                magic, inodes, ib, ibs, it, its, blocks, bb, bbs, data = sb
                assert magic == 0x19890604 and inodes == 4096
                assert data + blocks * 8 <= start + sectors
                image.seek(bb * 512)
                bitmap = image.read(bbs * 512)
                for i in range(len(bitmap) * 8):
                    assert bool(bitmap[i // 8] & (1 << (i % 8))) == (i == 0 or i >= blocks)
                image.seek(it * 512 + 512)
                assert image.read((its - 1) * 512) == bytes((its - 1) * 512)
                image.seek(data * 512 + 48)
                assert image.read(4096 - 48) == bytes(4096 - 48)
        print('PASS: boot, allocator/locks/threads, read-only startup, format/remount, 257-sector I/O')


if __name__ == '__main__':
    main()
