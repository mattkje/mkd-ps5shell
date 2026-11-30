#!/usr/bin/env python3
"""NID -> name map from ScePaf-RE .emd files: NID = first 4 bytes of SHA-1(name + nidsuffix).
usage: paf_nids.py <emd-dir> > nids.tsv   (library, nid, mangled, demangled-if-c++filt)"""
import hashlib, os, re, struct, sys, subprocess
rows = []
for f in sorted(os.listdir(sys.argv[1])):
    if not f.endswith('.emd'): continue
    suffix = ''; lib = None
    for line in open(os.path.join(sys.argv[1], f)):
        m = re.match(r'Library: (\S+) nidsuffix: "(.*)"', line)
        if m: lib, suffix = m.group(1), m.group(2)
        m = re.match(r'Library: (\S+) (function|variable): (\S+)', line)
        if m:
            h = hashlib.sha1((m.group(3) + suffix).encode()).digest()
            rows.append((m.group(1), m.group(2), struct.unpack('<I', h[:4])[0], struct.unpack('>I', h[:4])[0], m.group(3)))
names = [r[4] for r in rows]
filt = os.environ.get('CXXFILT')
dem = subprocess.run([filt], input='\n'.join(names), capture_output=True, text=True).stdout.split('\n') if filt else names
for r, d in zip(rows, dem):
    print(f'{r[0]}\t{r[1]}\t{r[2]:08X}\t{r[3]:08X}\t{r[4]}\t{d}')
