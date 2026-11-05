#!/bin/sh
set -eu
cd "$(CDPATH= cd "$(dirname "$0")" && pwd)"
command -v python3 >/dev/null 2>&1 || {
    echo '找不到 Python 3，請先執行 ./install.sh。' >&2
    exit 1
}
exec python3 scripts/dev.py configure "$@"
