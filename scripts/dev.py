#!/usr/bin/env python3
"""Shared checks, image/config preparation and Bochs launch; installation is in install.sh."""
import argparse
import fcntl
import os
import platform
from pathlib import Path
import shlex
import shutil
import signal
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def is_fedora():
    return sys.platform.startswith('linux') and Path('/etc/fedora-release').is_file()


def bochs_command():
    if is_fedora() and shutil.which('bochs-debugger'):
        return 'bochs-debugger'
    return 'bochs'


def toolchain():
    prefix = ('x86_64-elf-' if sys.platform == 'darwin' else
              'x86_64-linux-gnu-' if is_fedora() else 'i686-linux-gnu-')
    return {name: os.environ.get(name, prefix + suffix)
            for name, suffix in [('CC', 'gcc'), ('LD', 'ld')]}


def check_tools(test=False):
    tools = ['make', 'nasm', *toolchain().values()]
    tools.append('qemu-system-i386' if test else bochs_command())
    missing = []
    for command in tools:
        args = shlex.split(command)
        if not args or shutil.which(args[0]) is None:
            missing.append(command)
    if missing:
        raise RuntimeError('找不到工具：' + ', '.join(missing) + '；請先執行 ./install.sh。')
    return toolchain()


def probe_elf32(tools):
    # Executing both tools also detects loader/shared-library failures.
    with tempfile.TemporaryDirectory(prefix='kos-compiler-check-') as tmp:
        obj, linked = Path(tmp) / 'probe.o', Path(tmp) / 'linked.o'
        subprocess.run(shlex.split(tools['CC']) + [
            '-m32', '-std=gnu11', '-ffreestanding', '-fno-pie', '-fno-stack-protector',
            '-nostdinc', '-x', 'c', '-c', '-', '-o', str(obj)],
            input='void probe(void) {}\n', text=True, check=True)
        subprocess.run(shlex.split(tools['LD']) + ['-m', 'elf_i386', '-r', str(obj), '-o', str(linked)], check=True)
        header = linked.read_bytes()[:20]
        if len(header) < 20 or header[:6] != b'\x7fELF\x01\x01' or header[18:20] != b'\x03\x00':
            raise RuntimeError('工具鏈未產生 IA-32 ELF32；請檢查 CC／LD。')


def check_libraries(headless=False):
    binary = Path(shutil.which(bochs_command())).resolve()
    backend = 'nogui' if headless else ('sdl2' if sys.platform == 'darwin' else 'x')
    targets = [binary]
    for base in [binary.parent.parent / 'lib', binary.parent.parent / 'lib64']:
        targets.extend(base.glob(f'bochs*/plugins/libbx_{backend}_gui.so'))
        targets.extend(base.glob(f'*-linux-gnu/bochs/plugins/libbx_{backend}_gui.so'))
    inspector = 'otool' if sys.platform == 'darwin' else 'ldd'
    if shutil.which(inspector) is None:
        raise RuntimeError(f'找不到 {inspector}，無法檢查動態函式庫；請安裝系統開發工具。')
    for target in targets:
        if sys.platform == 'darwin':
            result = subprocess.run(['otool', '-L', str(target)], capture_output=True, text=True, check=True)
            for line in result.stdout.splitlines()[1:]:
                library = line.strip().split(' (')[0]
                # Apple's system libraries may reside only in the dyld shared cache.
                if library.startswith('/') and not library.startswith(('/usr/lib/', '/System/Library/')):
                    if not Path(library).exists():
                        raise RuntimeError(f'{target} 缺少動態函式庫：{library}')
        else:
            result = subprocess.run(['ldd', str(target)], capture_output=True, text=True)
            if 'not found' in result.stdout + result.stderr:
                raise RuntimeError(f'{target} 缺少動態函式庫：\n{result.stdout}{result.stderr}')


def bochs_info():
    result = subprocess.run([bochs_command(), '--help'], capture_output=True, text=True, timeout=15)
    text = result.stdout + result.stderr
    if '-rc' not in text:
        raise RuntimeError('Bochs 必須含內建 debugger；請使用 --enable-debugger 建置的版本。')
    return ['-debugger'] if '-debugger ' in text else []


def bios_files():
    command = shutil.which(bochs_command())
    if command is None:
        raise RuntimeError('找不到 Bochs；請先執行 ./install.sh。')
    executable = Path(command).resolve()
    directories = [executable.parent.parent / 'share/bochs',
                   Path('/usr/local/share/bochs'), Path('/usr/share/bochs'),
                   Path('/usr/share/vgabios')]
    if os.environ.get('BXSHARE'):
        directories.insert(0, Path(os.environ['BXSHARE']))
    def find(names):
        for directory in directories:
            for name in names:
                candidate = directory / name
                if candidate.is_file():
                    return candidate.resolve()
        raise RuntimeError(f'找不到 BIOS：{names[0]}；Ubuntu 請安裝 bochsbios／vgabios，Fedora 安裝 bochs-bios；或設定 BXSHARE。')
    return find(['BIOS-bochs-latest']), find(['VGABIOS-lgpl-latest', 'VGABIOS-lgpl-latest.bin', 'vgabios.bin'])


def create_images(directory):
    """Create missing flat images only; existing files are never initialized."""
    directory.mkdir(parents=True, exist_ok=True)
    for name, mb in [('60mb.img', 60), ('80mb.img', 80)]:
        path = directory / name
        if path.exists():
            if not path.is_file():
                raise RuntimeError(f'映像路徑不是檔案：{path}')
            continue
        # Whole 16-head/63-sector cylinders also work with older Bochs geometry detection.
        sectors = (mb * 1024 * 1024 // (16 * 63 * 512)) * 16 * 63
        with path.open('xb') as image:
            image.truncate(sectors * 512)
            if name == '80mb.img':
                mbr = bytearray(512)
                struct.pack_into('<B3sB3sII', mbr, 446, 0, b'\0'*3, 0x83, b'\0'*3,
                                 2048, sectors - 2048)
                mbr[510:] = b'\x55\xaa'
                image.seek(0)
                image.write(mbr)
        print(f'Created {path}（新資料碟只建立 MBR 分割區，未格式化 K_OS 檔案系統）', flush=True)


def write_config(path, headless=False):
    bios, vga = bios_files()
    disk = ROOT / 'bochs-2.8'
    display = 'nogui' if headless else ('sdl2' if sys.platform == 'darwin' else 'x')
    path.write_text(f'''# Generated by set.sh; local paths are not committed.
config_interface: textconfig
display_library: {display}
cpu: model=core2_penryn_t9600, count=1, ips=50000000
memory: guest=32, host=32, block_size=32
romimage: file="{bios}"
vgaromimage: file="{vga}"
ata0: enabled=1, ioaddr1=0x1f0, ioaddr2=0x3f0, irq=14
ata0-master: type=disk, mode=flat, path="{disk / '60mb.img'}"
ata0-slave: type=disk, mode=flat, path="{disk / '80mb.img'}"
boot: disk
log: "{path.parent / 'bochs.log'}"
panic: action=fatal
error: action=report
info: action=report
debug: action=ignore
''')


def main():
    parser = argparse.ArgumentParser(description='K_OS environment/configuration/launcher')
    parser.add_argument('action', choices=['check', 'configure', 'run'])
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--headless', action='store_true', help='使用 Bochs nogui console debugger')
    mode.add_argument('--test', action='store_true', help='只在暫存磁碟執行測試')
    args = parser.parse_args()
    if args.test:
        if args.action != 'run':
            parser.error('--test 只適用於 run.sh')
        tools = check_tools(test=True)
        subprocess.run([sys.executable, '-m', 'unittest', 'discover', '-s', str(ROOT / 'code/test'),
                        '-p', 'test_*.py'], check=True)
        subprocess.run([sys.executable, str(ROOT / 'code/test/smoke.py')],
                       env=dict(os.environ, **tools), check=True)
        return
    if args.action == 'check':
        distro = 'macOS' if sys.platform == 'darwin' else 'Linux'
        if sys.platform.startswith('linux'):
            try:
                distro = platform.freedesktop_os_release().get('PRETTY_NAME', 'Linux')
            except OSError:
                pass
        print(f'OS: {distro}; architecture: {platform.machine()}', flush=True)
        tools = check_tools()
        probe_elf32(tools)
        for command in [['make', '--version'], ['nasm', '-v']]:
            subprocess.run(command, check=True, stdout=subprocess.DEVNULL)
        bochs_info()
        check_libraries(args.headless)
        bios_files()
        print(f'OK: {tools}; ELF32、Bochs、BIOS 與核心及已找到的顯示模組函式庫檢查通過。')
        if shutil.which('qemu-system-i386'):
            print('選用測試工具 QEMU：已找到。')
        else:
            print('選用測試工具 QEMU：未安裝；不影響 Bochs，只有 ./run.sh --test 需要。')
        print('GUI 能否顯示仍取決於 X11／SDL2 及登入環境。')
        return
    runtime = ROOT / '.runtime'
    config = ROOT / 'bochs-2.8' / ('.bochsrc-headless' if args.headless else '.bochsrc')
    if args.action == 'configure':
        config.parent.mkdir(exist_ok=True)
        write_config(config, args.headless)
        create_images(ROOT / 'bochs-2.8')
        print(f'Generated {config}；缺少的映像已建立，請編譯後執行 sh bochs-2.8/gen.sh。')
        return
    debugger = bochs_info()
    if not config.is_file():
        raise RuntimeError('找不到 Bochs 設定；請先執行 ./set.sh' + (' --headless' if args.headless else '') + '。')
    for image in ['60mb.img', '80mb.img']:
        if not (ROOT / 'bochs-2.8' / image).is_file():
            raise RuntimeError('缺少映像；先執行 ./set.sh，再 make -C code all 與 sh bochs-2.8/gen.sh。')
    if sys.platform != 'darwin' and not args.headless and not os.environ.get('DISPLAY'):
        raise RuntimeError('沒有 DISPLAY；請在桌面／SSH X11 forwarding 執行，或使用 ./run.sh --headless。')
    runtime.mkdir(exist_ok=True)
    with (runtime / 'run.lock').open('w') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RuntimeError('此專案已有 run.sh 正在執行。')
        for image in ['60mb.img', '80mb.img']:
            if (ROOT / 'bochs-2.8' / (image + '.lock')).exists():
                raise RuntimeError(f'{image} 有 Bochs lock；請先退出 Bochs，確認沒有程序使用映像。')
        print('Bochs debugger：輸入 c 開始，Ctrl-C 暫停，q 離開。', flush=True)
        command = [bochs_command(), *debugger, '-q', '-f', str(config)]
        process = subprocess.Popen(command, cwd=runtime)
        # Ctrl-C belongs to the Bochs debugger, not its Python parent.
        previous = signal.signal(signal.SIGINT, signal.SIG_IGN)
        try:
            status = process.wait()
        finally:
            signal.signal(signal.SIGINT, previous)
        if status:
            raise subprocess.CalledProcessError(status, command)


if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, OSError, subprocess.SubprocessError) as error:
        print(f'ERROR: {error}', file=sys.stderr)
        sys.exit(1)
