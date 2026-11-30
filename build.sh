#!/usr/bin/env bash
# Builds mkd_ps5shell.suprx (no make/cmake on this machine). Needs VitaSDK at ~/.local/share/vitasdk.
set -euo pipefail
cd "$(dirname "$0")"
export VITASDK="${VITASDK:-$HOME/.local/share/vitasdk}" PATH="$HOME/.local/share/vitasdk/bin:$PATH"
mkdir -p build
arm-vita-eabi-gcc -std=gnu17 -O2 -Wall -Wl,-q -nostartfiles -fno-builtin src/main.c \
  -Lstubs -lScePaf_stub_weak -ltaihen_stub -lSceLibKernel_stub -lSceIofilemgr_stub -lSceKernelThreadMgr_stub -lSceCtrl_stub -lSceTouch_stub -lSceAppMgr_stub -lSceRtc_stub -lScePower_stub -lSceGxm_stub_weak -lSceAudio_stub -lSceAVConfig_stub_weak -o build/mkd_ps5shell.elf
python3 -I tools-check-imports.py build/mkd_ps5shell.elf
vita-elf-create -e exports.yml build/mkd_ps5shell.elf build/mkd_ps5shell.velf >/dev/null
vita-make-fself -c build/mkd_ps5shell.velf build/mkd_ps5shell.suprx
ls -l build/mkd_ps5shell.suprx
