#!/usr/bin/env python3
"""Fails if the plugin imports a PAF function SceShell itself doesn't import.

Our PAF imports are weak (PAF loads after us), so a function missing from this firmware's PAF
doesn't stop loading: calling it crashes the shell. Functions the 3.65 shell imports exist.
usage: tools-check-imports.py <plugin.elf>"""
import re, subprocess, sys, os
shell = {m.group(1) for l in open(os.path.expanduser('~/mkd-vita/shell-re/re/imports.tsv'))
         for m in [re.search(r'Sce\w+?_([0-9A-F]{8})', l)] if m}
shell |= {re.search(r'NID 0x([0-9A-F]{8})', l).group(1) for l in [] }
out = subprocess.run([os.path.expanduser('~/.local/share/vitasdk/bin/vita-elf-create'), '-v', '-e', 'exports.yml',
                      sys.argv[1], '/dev/null'], capture_output=True, text=True).stdout
bad = []
for lib, nid, name in re.findall(r'library_nid=0x[0-9A-F]+ \((ScePaf\w+)\) target_nid=0x([0-9A-F]{8}) \((\S+)\)', out):
    if nid not in shell:
        bad.append(f'{lib} {nid} {name}')
if bad:
    print('PAF imports the 3.65 shell does not use (may not exist, would crash):'); print('\n'.join(bad)); sys.exit(1)
print('import check ok')
