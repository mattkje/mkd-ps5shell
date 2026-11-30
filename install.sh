#!/usr/bin/env bash
# Installs (or with --remove, uninstalls) mkd_ps5shell.suprx on the Vita over vitacompanion's FTP:
#   ./install.sh <vita-ip>            upload to ur0:tai/ and add it under *main
#   ./install.sh <vita-ip> --remove   take it out of *main again (the file stays)
# Backs up ur0:tai/config.txt to backups/ first. Reboot the Vita afterwards.
set -euo pipefail
IP="${1:?usage: install.sh <vita-ip> [--remove]}"
MODE="${2:-install}"
HERE="$(cd "$(dirname "$0")" && pwd)"
FTP="ftp://$IP:1337"
ENTRY='ur0:tai/mkd_ps5shell.suprx'
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
mkdir -p "$HERE/backups"

curl -sS --ftp-method nocwd "$FTP//ur0:/tai/config.txt" -o "$W/config.txt"
cp "$W/config.txt" "$HERE/backups/config.txt.$(date +%Y%m%d-%H%M%S)"

python3 -I - "$W/config.txt" "$ENTRY" "$MODE" <<'PY'
import sys
path, entry, mode = sys.argv[1:]
text = open(path, newline='').read()
nl = '\r\n' if '\r\n' in text else '\n'
lines = [l for l in text.splitlines() if l.strip() != entry]
if mode != '--remove':
    for i, l in enumerate(lines):
        if l.strip() == '*main':
            j = i + 1
            while j < len(lines) and lines[j].strip() and not lines[j].startswith('*') and not lines[j].startswith('#'):
                j += 1
            lines.insert(j, entry)
            break
    else:
        lines += ['*main', entry]
open(path, 'w', newline='').write(nl.join(lines) + nl)
PY

if [ "$MODE" != "--remove" ]; then
  curl -sS --ftp-method nocwd -T "$HERE/build/mkd_ps5shell.suprx" "$FTP//ur0:/tai/mkd_ps5shell.suprx"
fi
curl -sS --ftp-method nocwd -T "$W/config.txt" "$FTP//ur0:/tai/config.txt"
echo "Done ($MODE). Reboot the Vita."
