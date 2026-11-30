# mkd-ps5shell

A PS5-style home screen for the PS Vita that runs **inside the Vita's own shell** (SceShell),
not as a separate app. A taiHEN user plugin (`*main`) hooks SceShell's PAF imports, hides the
bubble pages and draws its own layout with PAF widgets: a top bar (Games / Media tabs, battery,
clock), a row of rounded tiles with animated selection, the selected app's background art, a
game hub (title, last played, Play / "...", trophy card), a PS4/PS5-style Quick Menu on the PS
button, and the PS5 "Press the PS button" start screen instead of the peel lock screen.

Built for firmware **3.65** (HENkaku Ensō). Everything version-specific is verified at runtime
and falls back to the stock behaviour when it doesn't match.

## Screenshots

Taken from the Vita's USB video output (960x544).

| Home: art, game hub, trophy card | Options panel ("..." / Triangle) |
|---|---|
| ![Home](screenshots/home.png) | ![Options panel](screenshots/options-panel.png) |
| **Controller focus on the buttons** | **Controller focus on the top bar** |
| ![Buttons focus](screenshots/buttons-focus.png) | ![Top bar focus](screenshots/top-bar-focus.png) |

## Build and install

Needs VitaSDK (standard hard-float build) at `~/.local/share/vitasdk` with taiHEN (`vdpm taihen`).

```sh
stubs/make.sh                     # PAF stub libraries from ScePaf-RE's .emd export lists
./build.sh                        # -> build/mkd_ps5shell.suprx (also checks the PAF imports)
./install.sh <vita-ip>            # upload over FTP, add to *main in ur0:tai/config.txt (backs it up)
./install.sh <vita-ip> --remove   # take it out again
tools/assets.py <vita-ip>         # make and upload icons / background art (see below)
```

Then reboot the Vita. The plugin logs to `ux0:data/mkd-ps5shell.log`.

**If the shell won't start:** in VitaShell, delete `ur0:tai/mkd_ps5shell.suprx` and reboot
(holding L at boot did *not* skip plugins on this Vita). A crash guard
(`ux0:data/mkd-ps5shell.guard`) also skips the home screen changes on the next boot if the
previous one crashed within ~20 s of building it.

## Building your own

**docs/CONTEXT.md** collects everything found along the way (which PAF calls work on 3.65, the
shell's page and widget IDs, where the data lives, and the rules that each cost a crash), so you
or your AI assistant can start from there. CLAUDE.md points Claude Code at it.

## Layout

- `src/main.c` – the plugin. `src/appdb.h` – a read-only SQLite reader (the shell's own SQLite
  is a private library) for `ur0:shell/db/app.db` and the trophy database.
  `src/masks.h` – generated textures (`tools/make_masks.py`): corner masks, rings, quarter discs.
- `tools/assets.py` – icons and art in `ux0:data/mkd-ps5shell/{icons,art}/<TITLEID>.png`
  (128x128 and 960x544, 8-bit paletted): drawn stock icons (`tools/stock_icons.py`), HexFlow box
  art, Steam key art, or blurred fallbacks. Downloads stay in `assets/` (not committed).
- `re/` – reverse-engineering helpers: `rco2xml.py` (RCO/CXML → XML), `gim2png.py`,
  `paf_nids.py` (NID = SHA-1(name + "PAF")), Ghidra headless scripts.
- `probe/` – tiny diagnostic plugins used to find out why the first builds didn't load.

## Things learned the hard way

- PAF loads **after** taiHEN starts `*main` plugins: strong PAF imports stop the plugin from
  loading, so they're weak, and hooking the shell's PAF imports waits until they're bound.
- A weak import of a PAF function this firmware doesn't have crashes when called: `build.sh`
  only allows PAF functions SceShell itself imports (`tools-check-imports.py`).
- IDParam strings must point at PAF's shared `empty_string`. IDParam hashes are the first four
  bytes of SHA-1 of the name; in SceShell's code they appear only as `movw`/`movt` pairs.
- PAF crashes (rather than failing) when a surface pool is full, and taking video or system
  memory for our own pool broke or starved the shell. Icons share the default pool (at most ~9
  loaded); background art borrows LiveArea's 1 MB pool while no app is running.
- Icons are 128x128 `P8_ABGR` linear textures: they're rounded by pointing corner pixels at a
  palette entry made transparent.
- SceShell is a relocatable executable: its load address varies per boot. The unlock handler is
  found from known call sites and its code bytes are checked before use.
