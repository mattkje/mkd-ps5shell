# How this was built: context for modding the PS Vita shell

Everything we learned while building mkd-ps5shell, so you (or an AI assistant working with you)
can build your own SceShell mods without redoing the reverse engineering. Firmware **3.65**
(HENkaku Ensō); most of it applies to 3.60–3.74, addresses do not.

## 1. The approach

The home screen, LiveArea, lock screen, status bar and quick menu are all parts of **SceShell**
(`vs0:vsh/shell/shell.self`), built on Sony's UI framework **PAF** (`libpaf.suprx`). Each part is a
*PAF plugin* (`topmenu_plugin`, `livearea_plugin`, `power_manage_plugin`, `indicator_plugin`,
`impose_plugin`, …) with an `.rco` resource file (layouts, styles, textures, strings).

A **taiHEN user plugin under `*main`** in `ur0:tai/config.txt` runs inside SceShell. From there:

- hook **SceShell's imports** of PAF functions with `taiHookFunctionImport` (no fixed addresses);
- call PAF yourself to create widgets on the shell's own pages;
- run per-frame code on PAF's UI thread with `paf::common::MainThreadCallList::Register`.

## 2. Tools and setup

- **VitaSDK**: the *standard hard-float* build (`master-linux-vX`), not the `vita_softfp`
  autobuild. taiHEN headers/stubs: `vdpm taihen`. GCC 15 defaults to C23, which breaks
  `TAI_CONTINUE` (`()` means no arguments): compile with `-std=gnu17`.
- **Decrypting the shell**: on the Vita, FAGDec (TeamFAPS/PSVita-RE-tools) →
  `ux0:FAGDec/vsh/shell/shell.self.elf`.
- **Ghidra** + **VitaLoaderRedux** (CreepNT) for NIDs. Check which Ghidra versions the loader
  release supports.
- **PAF names**: GrapheneCt/ScePaf-RE has headers and `.emd` export lists. A PAF NID is
  `SHA-1(mangled name + "PAF")[0:4]` read **little-endian** (`re/paf_nids.py`). That named ~76% of
  SceShell's 865 PAF imports.
- **Stubs**: turn the `.emd` lists into a VitaSDK NID yml, run `vita-libs-gen`, assemble each
  `.S` with `--defsym GEN_WEAK_EXPORTS=0/1` (`stubs/make.sh`). Call PAF from C with asm labels:
  `void *paf_plugin_find(const char *) __asm__("_ZN3paf6Plugin4FindEPKc");` (`this` comes first).
- **RCO files** are CXML ("RCOF"): `re/rco2xml.py` → XML + embedded files; textures are GIM
  (`re/gim2png.py`).
- Ghidra headless scripts in `re/ghidra/`: `ExportOverview` (decompile users of a string),
  `DecompileAt`, `CallersOf`, `FindMovwMovt`, `ApplyNidNames`.

## 3. Hard rules (each one cost a crash)

1. **PAF loads after taiHEN starts `*main` plugins.** A strong PAF import makes your plugin fail
   to load. Link PAF **weak** (`libScePaf_stub_weak`). Hooking SceShell's PAF imports at
   `module_start` returns `0x9001000A` (stub not resolved), so retry from a thread every 1 ms
   until it works (~250 ms).
2. **A weak import of a function this firmware's PAF doesn't have loads fine and crashes when
   called.** `ScePaf-RE` headers come from newer firmware (e.g. `Widget::Hide` doesn't exist on
   3.65). Only call PAF functions SceShell itself imports (`tools-check-imports.py`).
3. **IDParam** = `{ paf::string id (12 bytes: ptr, len, alloc); uint32 hash }`. The empty string
   must point at PAF's shared `empty_string` (a data import): take it from a freshly constructed
   `paf::Plugin::InitParam` (its first word). With your own `""`, `FindChild` crashes.
4. **IDParam hash = first 4 bytes of SHA-1(name), big-endian.** RCO "id" values are these
   hashes. In SceShell's code they only appear as `movw`/`movt` pairs, never as 4 bytes in a row.
5. **Surface pools:** PAF **crashes (rather than failing) when a pool is full**. Creating your own
   pool (`GraphMem::AllocOSMemory` + `SurfacePool` ctor) broke the shell: video memory crashed it
   at boot, system memory starved it (other code in the shell, e.g. vitacompanion's FTP, stopped
   working). Use `gutil::GetDefaultSurfacePool()` and keep only a few textures loaded (~9 icons
   of 128x128). Big pictures can borrow LiveArea's 1 MB pool (see 6).
6. **Touch widgets only on PAF's UI thread** (the PageOpen hook and MainThreadCallList run there).
7. **SceShell is relocatable** (ELF type 0xFE04): its load address changes per boot. Find it from
   a known call site's return address, and verify code bytes before calling anything by offset.
8. **The shell receives pad input while a game is in front.** Ignore input after you launch an
   app until the PS button brings the home screen back.
9. **Don't hook `sceIoOpen` in SceShell/ScePaf** for logging: it crashed the shell at boot.
10. Keep a crash guard (a marker file while you build your UI; skip on the next boot if present)
    and a recovery path (delete the plugin with VitaShell). Holding L at boot did not skip
    plugins on our setup.

## 4. PAF calls that work on 3.65 (all imported by SceShell)

| What | Function (mangled names in `src/main.c`) | Notes |
|---|---|---|
| Find a plugin | `Plugin::Find("topmenu_plugin")` | |
| Create a widget | `Plugin::CreateWidget(parent, "plane"/"text", IDParam name, IDParam style)` | style must exist in that plugin's RCO |
| Position / size / colour | `Widget::SetPos/SetSize/SetColor(v4 const&, Timer*, int anim, int, float, cb, ud)` | anim ids 0x10000 move, 0x10001 colour, 0x10004 size |
| Hide | `Widget::SetShowAlpha(float, Timer*, 0x10002, int, float, cb)` | hidden widgets get no input |
| Find a child | `Widget::FindChild(IDParam const&, 0)` | direct children only |
| Set a texture | virtual at vtable **+0x100**: `SetTexture(intrusive_ptr<Surface> const&)` | NULL drops it |
| Set text | virtual at vtable **+0x11C**: `SetString(wstring const&)` | wstring = (UTF-16 ptr, len, alloc) |
| Load a picture | `graph::Surface::Load(&result, pool, buf, int64 size, LoadOption*)` | LoadOption zeroed, [0x68]=1, [0x6C]=1, [0x84]=-1; error at +0x0C |
| Raw texture | `Surface::GetRawTexture()` + `sceGxmTextureGet*` (weak SceGxm) | icons are 128x128 **P8_ABGR linear** |
| Plugin texture | `Plugin::GetTexture(&result, plugin, IDParam)` | returns a **copy**: editing it doesn't change existing widgets |
| UI thread callback | `common::MainThreadCallList::Register(fn, ud)` | runs every frame until Unregister |
| UI sounds | `Framework::PlayCommonSE(fw, int id, float vol, bool)` | ids used by the shell: 1, 0x0D, 0x1B, 0x1C (unlock), 0x25–0x2A |
| Default pool | `gutil::GetDefaultSurfacePool()` | shared, small |

Useful RCO styles: topmenu text `0x19CBEC9C` (20 px), `0x9DF1A73E` (26 px), `0xF7EA5FC0`
(28 px bold), `0x6CD0050B` (42.7 px centred); livearea `0x8ADBC76E` (20 px bold, centred both
ways). A style from another plugin works if you create the widget through that plugin.

## 5. Shell structure we mapped (3.65)

- **Home**: `topmenu_plugin` page `0x5E9535B3` (bubbles = scroll view `0x9CC405A3`, which also
  holds the LiveAreas) and `0x9F7C030D`. Hiding the scroll view hides bubbles *and* LiveArea.
- **Status bar**: `indicator_plugin` page `0xFFD7E3F0`, bar plane `0x3A375CEF`. The indicator
  animates the bar back in: move it off screen and re-hide it regularly. Pop-ups come from its
  templates.
- **Lock screen**: `power_manage_plugin` pages `0x2D42C31C` (wallpaper, plane `0xD487E9DD`) and
  `0xA3C0A317` (clock template `0xF5228777`, peel). The peel-complete handler is
  `FUN_8123dab4` (link address): `lock->vtable[3](lock, 0)` plus `PlayCommonSE(0x1C)`. Call it
  (relocated, bytes verified) to unlock from your own button.
- **Power dialog**: `power_manage_plugin` templates `0x26ED2778` + `0xA50912E8`/`0x0EFF7771`.
  Its widgets were not reachable through `FindChild` from TemplateOpen's parent.
- **Boot**: `FUN_8100102c` loads each UI plugin with `Plugin::InitParam{ name, rco path,
  "__main__", 5 callbacks }`; LiveArea gets a 1 MB video-memory pool
  `SceShellLiveareaSurfacePool`. Hook SceShell's import of the `SurfacePool` constructor
  (ScePafGraphics `0xA070D6A7`, NID `0xEEC40427`) to capture it.
- PS button: visible to the shell as `SCE_CTRL_PSBUTTON` (`0x10000`) on the home screen.

## 6. Data you can read

- **Apps**: `ur0:shell/db/app.db` (SQLite; the shell's own SQLite is a private library, so
  `src/appdb.h` reads the file format directly, overflow pages included). `tbl_appinfo_icon`
  (pageId, pos, iconPath, title, …, titleId) + `tbl_appinfo_page` give the bubble order;
  `tbl_appinfo` key `572932585` = title, `281125600` = trophy NP id; `tbl_uri` = launch schemes
  for system apps (`music:`, `video:`, `photo:`, `psns:`, …).
- **Icons**: `ur0:appmeta/<titleid>/icon0.png` (readable copies; `ux0:app/*/sce_sys` is
  encrypted for retail games). LiveArea art: `ur0:appmeta/<id>/livearea/contents/bg0.png`,
  `pic0.png`.
- **Trophies**: `ur0:user/00/trophy/db/trophy_local.db`, `tbl_trophy_title` (npcommid,
  progress, unlocked, total, title).
- **PSN activity feed**: `ur0:user/00/shell/db/act.db`, `tbl_statusMainTable`.
- **Profile**: `ur0:user/00/np/myprofile.dat` (online id at offset 0, avatar URL inside).
- Running apps: `sceAppMgrGetRunningAppIdListForShell` → `GetProcessIdByAppIdForShell` →
  `AppParamGetString(pid, 12)` (title id). Filter out system background processes.
- Launch: `sceAppMgrLaunchAppByUri(0x20000, "psgm:play?titleid=X")` (0x20000 = no LiveArea);
  system apps by their scheme, or `sceAppMgrLaunchAppByName2ForShell`.

## 7. Tricks

- **Rounded corners**: corner-mask planes tinted to the background; or rounded rects from a
  middle band + strips + quarter-disc textures (no overlaps, so translucency works); or round
  the icon itself by pointing corner pixels at a palette entry made transparent.
- **Text without a measuring API**: use a centred style and centred boxes.
- **Animation**: ease toward targets in the frame callback (`x += (target - x) * 0.3`).
- **Music**: a thread feeding `sceAudioOutOutput` from raw PCM, gated by a heartbeat from the
  frame callback.
- **Screenshots** for testing: the Vita's USB video plugin shows up as a V4L2 device on the PC
  (`ffmpeg -f v4l2 -input_format nv12 -video_size 960x544`). Remote input via vitacompanion
  (`press cross; wait 90ms; release cross` on TCP 1338). Never press Cross without looking.

## 8. Not solved

- The system notification list (only pop-ups and the PSN activity feed were found).
- LiveArea's update check and manual (no URI; buttons inside LiveArea).
- Restyling the power dialog and the busy spinner: their widgets and textures weren't reachable.
- The Settings app is a separate process: it needs its own plugin (`*NPXS10015`).
