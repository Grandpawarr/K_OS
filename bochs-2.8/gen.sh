#!/bin/sh
set -eu
[ "$#" -eq 0 ] || { echo '用法：gen.sh（先執行 set.sh 準備映像）' >&2; exit 2; }

# Resolve paths from this script so callers can run it from any directory.
cd "$(CDPATH= cd "$(dirname "$0")" && pwd)"
out=../code/out
image=60mb.img

[ ! -e "$image.lock" ] || {
    echo "$image is locked by Bochs; stop the emulator before writing." >&2
    exit 1
}

for spec in mbr.bin:512 loader.bin:2048 kernel.bin:102400; do
    file=${spec%:*}
    limit=${spec#*:}
    [ -f "$out/$file" ] && [ -r "$out/$file" ] || {
        echo "Missing $out/$file; run make all in code/ first." >&2
        exit 1
    }
    size=$(wc -c < "$out/$file")
    [ "$size" -gt 0 ] && [ "$size" -le "$limit" ] || {
        echo "$file has invalid size (limit: $limit bytes)." >&2
        exit 1
    }
    if [ "$file" = mbr.bin ] && [ "$size" -ne 512 ]; then
        echo 'mbr.bin must be exactly 512 bytes.' >&2
        exit 1
    fi
done
[ -f "$image" ] && [ -w "$image" ] || {
    echo "Missing or unwritable $image; run ../set.sh to create missing images; check permissions if it exists." >&2
    exit 1
}
[ "$(wc -c < "$image")" -ge 104960 ] || {
    echo "$image is too small for LBA 0-204." >&2
    exit 1
}

dd if="$out/mbr.bin" of="$image" bs=512 count=1 conv=notrunc
dd if="$out/loader.bin" of="$image" bs=512 count=4 seek=1 conv=notrunc
dd if="$out/kernel.bin" of="$image" bs=512 count=200 seek=5 conv=notrunc
echo "Updated $image (MBR + Loader + Kernel); data disk unchanged."
