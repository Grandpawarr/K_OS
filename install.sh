#!/bin/sh
set -eu

dry_run=0
case "${1:-}" in
    --dry-run) dry_run=1 ;;
    --help|-h) echo '用法：./install.sh [--dry-run]（安裝工具與 Bochs 所需的套件依賴）'; exit 0 ;;
    '') ;;
    *) echo '用法：./install.sh [--dry-run]' >&2; exit 2 ;;
esac
[ "$#" -le 1 ] || { echo '參數過多' >&2; exit 2; }

run() {
    printf '+ %s\n' "$*"
    if [ "$dry_run" -eq 0 ]; then "$@"; fi
}
root() {
    if [ "$(id -u)" -eq 0 ]; then run "$@"; else run sudo "$@"; fi
}

case "$(uname -s)" in
    Darwin)
        command -v brew >/dev/null 2>&1 || {
            echo '請先安裝 Homebrew：https://brew.sh/ （並備妥 Xcode Command Line Tools）' >&2
            exit 1
        }
        run brew install python nasm x86_64-elf-gcc bochs qemu
        ;;
    Linux)
        if command -v dnf >/dev/null 2>&1 && { [ -f /etc/fedora-release ] || ! command -v apt-get >/dev/null 2>&1; }; then
            root dnf install -y make python3 nasm gcc-x86_64-linux-gnu binutils-x86_64-linux-gnu \
                bochs bochs-debugger bochs-bios qemu-system-x86
        elif command -v apt-get >/dev/null 2>&1; then
            root apt-get update
            root apt-get install -y make python3 nasm gcc-i686-linux-gnu binutils-i686-linux-gnu \
                bochs bochs-x bochsbios vgabios qemu-system-x86
        else
            echo '自動安裝支援 Ubuntu/Debian、Fedora 與 macOS；其他 Linux 請手動準備依賴。' >&2
            exit 1
        fi
        ;;
    *) echo '不支援此 OS（需要 Linux 或 macOS）。' >&2; exit 1 ;;
esac
if [ "$dry_run" -eq 0 ]; then
    echo '安裝完成；自動執行 check.sh。'
    exec /bin/sh "$(dirname "$0")/check.sh"
fi
