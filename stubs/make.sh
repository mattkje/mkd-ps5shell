#!/usr/bin/env bash
# Rebuilds libScePaf_stub.a / libScePaf_stub_weak.a for every ScePaf* library from ScePaf-RE's
# .emd export lists (NID = SHA-1(mangled name + "PAF")[0:4], via shell-re/re/paf_nids.tsv).
set -euo pipefail
cd "$(dirname "$0")"
export PATH="$HOME/.local/share/vitasdk/bin:$PATH"
EMD="$HOME/mkd-vita/shell-re/dl-paf/ScePaf-RE/lib"
NIDS="$HOME/mkd-vita/shell-re/re/paf_nids.tsv"
python3 -I - "$EMD" "$NIDS" > ScePaf.yml <<'PY'
import os, re, sys
emd, nids = sys.argv[1:]
libs = {}
for f in sorted(os.listdir(emd)):
    for l in open(os.path.join(emd, f)):
        m = re.match(r'Library: (ScePaf\w+) libnamenid: (0x[0-9A-Fa-f]+)', l)
        if m: libs[m.group(1)] = int(m.group(2), 16)
funcs = {k: {} for k in libs}
for l in open(nids):
    lib, kind, le, be, mangled, dem = l.rstrip('\n').split('\t')
    if lib in funcs and kind == 'function': funcs[lib][mangled] = le
print('version: 2\nfirmware: 3.60\nmodules:\n  ScePaf:\n    nid: 0x00000000\n    libraries:')
for lib, nid in sorted(libs.items()):
    print(f'      {lib}:\n        kernel: false\n        nid: 0x{nid:08X}\n        functions:')
    for n, v in sorted(funcs[lib].items()): print(f'          {n}: 0x{v}')
PY
rm -rf gen && vita-libs-gen ScePaf.yml gen >/dev/null
mkdir -p gen/obj gen/objw
for f in gen/ScePaf_*.S; do
  b=$(basename "$f" .S)
  arm-vita-eabi-as --defsym GEN_WEAK_EXPORTS=0 "$f" -o "gen/obj/$b.o"
  arm-vita-eabi-as --defsym GEN_WEAK_EXPORTS=1 "$f" -o "gen/objw/$b.o"
done
rm -f libScePaf_stub.a libScePaf_stub_weak.a
arm-vita-eabi-ar rcs libScePaf_stub.a gen/obj/*.o
arm-vita-eabi-ar rcs libScePaf_stub_weak.a gen/objw/*.o
echo "stubs: $(ls gen/obj | wc -l) functions in $(grep -c 'kernel: false' ScePaf.yml) libraries"
