# CLAUDE.md

This repo is a taiHEN plugin that replaces the PS Vita home screen from inside SceShell, using
Sony's PAF UI framework. Read **docs/CONTEXT.md** first: it has the reverse-engineering
findings (PAF calls that work on 3.65, IDs of the shell's pages, data sources) and the hard rules
that each cost a crash.

Working rules:

- Build with `./build.sh`; it refuses PAF imports SceShell doesn't import itself (a missing one
  crashes the shell when called).
- Install with `./install.sh <vita-ip>`, test on the device, read `ux0:data/mkd-ps5shell.log`.
- Keep the crash guard and the recovery path (delete `ur0:tai/mkd_ps5shell.suprx` in VitaShell).
- Change one risky thing per build; anything touching memory pools or file I/O hooks has crashed
  the shell before.
- Don't commit Sony files (decrypted modules, RCO contents) or downloaded art.
