// MKD PS5 shell: a PS5-style home screen inside the Vita's own shell (SceShell).
//
// Loaded into SceShell (*main in ur0:tai/config.txt). It hooks SceShell's import of
// paf::Plugin::PageOpen(IDParam); when the home screen ("topmenu_plugin") opens its bubble page
// it hides the bubbles and draws its own layout on that page: a dark background and a row of
// game tiles with the installed apps' icons. A per-frame callback on PAF's UI thread moves the
// selection with the D-pad or a tap. Everything is logged to ux0:data/mkd-ps5shell.log.
//
// Rules learned the hard way (see ~/mkd-vita/shell-re notes):
//  - PAF imports are weak (PAF loads after taiHEN starts us), so calling a PAF function this
//    firmware lacks crashes the shell: build.sh only allows functions SceShell itself imports.
//  - IDParam strings must point at paf's shared empty_string.
//  - Only touch widgets on PAF's UI thread (PageOpen and MainThreadCallList run there).
// Only imports are hooked (no fixed SceShell addresses).
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/appmgr.h>
#include <psp2/rtc.h>
#include <psp2/power.h>
#include <psp2/gxm.h>
#include <psp2/audioout.h>
#include <psp2/avconfig.h>
#include <psp2/kernel/processmgr.h>
#include <taihen.h>
#include <stdint.h>
#include <stdarg.h>

#define LIB_PAF_TOPLEVEL 0x4D9A9DD0
#define NID_PAGEOPEN_ID 0x30B442D9  // Plugin::PageOpen(IDParam const&, PageOpenParam const&)

#define ANIM_MOVE 0x10000
#define ANIM_COLOR 0x10001
#define ANIM_SHOW_ALPHA 0x10002
#define ANIM_SIZE 0x10004

// ---------- PAF ----------
// string (ptr, length, allocator) and IDParam (string id + hash), 16 bytes.
typedef struct { const char *ptr; uint32_t len; uint32_t alloc; } paf_string;
typedef struct { paf_string id; uint32_t hash; } paf_idparam;
typedef struct { float x, y, z, w; } __attribute__((aligned(16))) paf_v4;

// PAF functions by their C++ names (stubs/libScePaf_stub_weak.a). `this` comes first.
void *paf_plugin_find(const char *name) __asm__("_ZN3paf6Plugin4FindEPKc");
void *paf_plugin_create_widget(void *plugin, void *parent, const char *type, const paf_idparam *name, const paf_idparam *style)
    __asm__("_ZN3paf6Plugin12CreateWidgetEPNS_2ui6WidgetEPKcRKNS_7IDParamES8_");
void paf_initparam_ctor(void *self) __asm__("_ZN3paf6Plugin9InitParamC1Ev");
int paf_widget_set_color(void *w, const paf_v4 *v, void *timer, int id, int opt, float delay, void *cb, void *ud)
    __asm__("_ZN3paf2ui6Widget8SetColorERKNS_4math2v4EPNS_5TimerEiifPFvS7_PNS0_12AnimListenerEPvSA_SA_ESA_");
int paf_widget_set_pos(void *w, const paf_v4 *v, void *timer, int id, int opt, float delay, void *cb, void *ud)
    __asm__("_ZN3paf2ui6Widget6SetPosERKNS_4math2v4EPNS_5TimerEiifPFvS7_PNS0_12AnimListenerEPvSA_SA_ESA_");
int paf_widget_set_size(void *w, const paf_v4 *v, void *timer, int id, int opt, float delay, void *cb, void *ud)
    __asm__("_ZN3paf2ui6Widget7SetSizeERKNS_4math2v4EPNS_5TimerEiifPFvS7_PNS0_12AnimListenerEPvSA_SA_ESA_");
void *paf_widget_find_child(void *w, const paf_idparam *id, int option)
    __asm__("_ZN3paf2ui6Widget9FindChildERKNS_7IDParamEi");
int paf_widget_set_show_alpha(void *w, float alpha, void *timer, int id, int opt, float delay, void *cb)
    __asm__("_ZN3paf2ui6Widget12SetShowAlphaEfPNS_5TimerEiifPFvS3_PNS0_12AnimListenerEPvS6_S6_E");
int paf_main_thread_register(void (*fn)(void *), void *ud)
    __asm__("_ZN3paf6common18MainThreadCallList8RegisterEPFvPvES2_");
int paf_main_thread_unregister(void (*fn)(void *), void *ud)
    __asm__("_ZN3paf6common18MainThreadCallList10UnregisterEPFvPvES2_");
void *paf_default_surface_pool(void) __asm__("_ZN3paf5gutil21GetDefaultSurfacePoolEv");
// static intrusive_ptr<Surface> Load(SurfacePool*, void *buf, int64 size, LoadOption*): the result
// comes back through a hidden first pointer (intrusive_ptr = one Surface*).
void paf_surface_load(void **result, void *pool, void *buf, long long size, void *option)
    __asm__("_ZN3paf5graph7Surface4LoadEPNS0_11SurfacePoolEPvxPNS1_10LoadOptionE");
void paf_surface_release(void *surface) __asm__("_ZN3paf5graph7Surface7ReleaseEv");
void *paf_framework_instance(void) __asm__("_ZN3paf9Framework8InstanceEv");
void paf_play_common_se(void *fw, int id, float volume, int flag) __asm__("_ZN3paf9Framework12PlayCommonSEEifb");

// The shell's own UI sounds (ids as SceShell uses them: 1 list cursor, 0x27 app launcher,
// 0x28 / 0x26 home screen, 0x1C unlock).
#define SE_MOVE 1
#define SE_START 0x27
#define SE_OPEN 0x28
#define SE_CLOSE 0x26
static int set_sounds;  // (our settings, below)
static void se(int id) {
  if (!set_sounds) return;
  void *fw = paf_framework_instance();
  if (fw) paf_play_common_se(fw, id, 1.0f, 0);
}
// intrusive_ptr<Surface> Plugin::GetTexture(IDParam const&): result pointer first, then `this`
void paf_plugin_get_texture(void **result, void *plugin, const paf_idparam *id) __asm__("_ZN3paf6Plugin10GetTextureERKNS_7IDParamE");
void *paf_surface_raw_texture(void *surface) __asm__("_ZN3paf5graph7Surface13GetRawTextureEv");
void *paf_alloc_os_memory(int device_type, unsigned size, const char *name, void *option)
    __asm__("_ZN3paf8GraphMem13AllocOSMemoryENS0_10DeviceTypeEjPKcPNS0_6OptionE");
void paf_surface_pool_ctor(void *self, void *mem, int size, const char *name, const void *heap_option, int type)
    __asm__("_ZN3paf5graph11SurfacePoolC1EPviPKcPKNS_6memory13HeapAllocator6OptionENS1_10MemoryTypeE");

// ---------- log ----------
static void log_line(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  int n = sceClibVsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n <= 0) return;
  if (n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;
  SceUID fd = sceIoOpen("ux0:data/mkd-ps5shell.log", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
  if (fd < 0) return;
  sceIoWrite(fd, buf, n);
  sceIoClose(fd);
}

// ---------- IDParam ----------
// PAF compares empty strings against its shared empty_string object, a data import we can't
// take from a weak stub, so read it from a string PAF builds itself: InitParam's first member.
static const char *empty_string;

static int find_empty_string(void) {
  static uint32_t buf[0x80];  // InitParam is ~0x90 bytes; never destroyed on purpose
  if (empty_string) return 1;
  paf_initparam_ctor(buf);
  if (!buf[0] || buf[1] != 0) { log_line("empty_string: unexpected InitParam %08X %08X\n", buf[0], buf[1]); return 0; }
  empty_string = (const char *)buf[0];
  return 1;
}

static paf_idparam idparam(uint32_t hash) {
  paf_idparam p = { { empty_string, 0, 0 }, hash };
  return p;
}

// ---------- crash guard ----------
// A marker file exists from building the home page until it has run ~20 s. If it's still there at
// the next boot, something in that window crashed the shell, so we skip it instead. Written with content and synced:
// an empty, unsynced file didn't survive the Vita shutting down after a crash.
#define GUARD_FILE "ux0:data/mkd-ps5shell.guard"
static int guard_tripped(void) {
  SceUID fd = sceIoOpen(GUARD_FILE, SCE_O_RDONLY, 0);
  if (fd < 0) return 0;
  sceIoClose(fd);
  return 1;
}
static void guard_set(void) {
  SceUID fd = sceIoOpen(GUARD_FILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
  if (fd < 0) return;
  sceIoWrite(fd, "building home page\n", 19);
  sceIoSyncByFd(fd, 0);
  sceIoClose(fd);
  sceIoSync("ux0:", 0);
}
static void guard_clear(void) { sceIoRemove(GUARD_FILE); }
static int skip_home;

// ---------- widgets ----------
// topmenu_plugin.rco ids (an RCO id value is the widget's IDParam hash)
#define TOPMENU_SCROLL_VIEW 0x9CC405A3  // the bubble pages
#define PLANE_STYLE 0xA5AEFD0B           // a plane style from topmenu_plugin.rco
#define TEXT_SMALL 0x19CBEC9C            // text styles from topmenu_plugin.rco: 20 px, one line
#define TEXT_BODY 0x9DF1A73E             //   26 px, one line, left margin 20
#define TEXT_TITLE 0xF7EA5FC0            //   28 px bold with shadow, up to 2 lines
#define MKD_ID(n) (0x4D4B0000u | (n))    // our widget ids: "MK" + a number

static void set_size(void *w, float x, float y) { paf_v4 v = { x, y, 0, 0 }; paf_widget_set_size(w, &v, 0, ANIM_SIZE, 0, 0.0f, 0, 0); }
static void set_pos(void *w, float x, float y) { paf_v4 v = { x, y, 0, 0 }; paf_widget_set_pos(w, &v, 0, ANIM_MOVE, 0, 0.0f, 0, 0); }
static void set_color(void *w, float r, float g, float b, float a) { paf_v4 v = { r, g, b, a }; paf_widget_set_color(w, &v, 0, ANIM_COLOR, 0, 0.0f, 0, 0); }

// Screen coordinates: PAF has (0,0) in the middle with y up; layouts below are measured from the
// top-left like a screenshot, so convert.
#define SX(x) ((x) - 480.0f)
#define SY(y) (272.0f - (y))

static void *make_widget(void *plugin, void *parent, const char *type, uint32_t id, uint32_t style_id) {
  paf_idparam name = idparam(id);
  paf_idparam style = idparam(style_id);
  void *w = paf_plugin_create_widget(plugin, parent, type, &name, &style);
  if (!w) log_line("%s 0x%08X: create failed\n", type, id);
  return w;
}
static void *make_plane(void *plugin, void *parent, uint32_t id) { return make_widget(plugin, parent, "plane", id, PLANE_STYLE); }

// A text widget's virtual SetString(wstring const&) is at vtable +0x11C (as SceShell calls it).
// paf::wstring is (UTF-16 pointer, length, allocator) like paf::string; PAF copies it.
typedef struct { const uint16_t *ptr; uint32_t len; uint32_t alloc; } paf_wstring;

static void set_text(void *w, const char *utf8) {
  static uint16_t buf[128];
  int n = 0;
  const uint8_t *s = (const uint8_t *)utf8;
  while (*s && n < 127) {
    uint32_t c = *s++;
    if (c >= 0xC0 && c < 0xE0 && *s) c = ((c & 0x1F) << 6) | (*s++ & 0x3F);
    else if (c >= 0xE0 && c < 0xF0 && s[0] && s[1]) { c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F); s += 2; }
    else if (c >= 0xF0) { c = '?'; while ((*s & 0xC0) == 0x80) s++; }
    buf[n++] = (uint16_t)c;
  }
  buf[n] = 0;
  paf_wstring ws = { buf, (uint32_t)n, 0 };
  void **vtable = *(void ***)w;
  ((int (*)(void *, paf_wstring *))vtable[0x11C / 4])(w, &ws);
}

// A text box of size w x h whose left/top edge is at (x, y) from the screen's top-left.
static void *make_text(void *plugin, void *parent, uint32_t id, uint32_t style, float x, float y, float w, float h) {
  void *t = make_widget(plugin, parent, "text", id, style);
  if (!t) return 0;
  set_size(t, w, h);
  set_pos(t, SX(x + w / 2.0f), SY(y + h / 2.0f));
  return t;
}

// ---------- apps ----------
// The home screen's apps from the shell's database, in bubble order (page, then position), with
// their titles and icon paths. Games tab = everything but system apps (NPXS*), Media tab = the
// system apps (Videos, Music, Photos, Browser, Store...), like the PS5.
#define TAB_GAMES 0
#define TAB_MEDIA 1
#include "appdb.h"
#include "masks.h"
#define MAX_APPS 96
typedef struct {
  char id[16]; char title[64]; char icon[72]; char scheme[24]; char np[16];
  int scheme_flag, page, pos, tab;
  int trophy_progress, trophy_got, trophy_total;  // progress -1: no trophies
  uint64_t last_played;                           // RTC tick (microseconds), 0 = never (seen by us)
  int library;                                    // the "Game Library" tile, not an app
} app_t;
static app_t apps[MAX_APPS];
static int library_index = -1;  // apps[] entry of the Game Library tile
static int app_count;

typedef struct { int id, no; } page_map;
static page_map pages[64];
static int page_count;

static void copy_col(char *dst, int size, db_col *c) {
  int n = c->type == 2 ? c->len : 0;
  if (n > size - 1) n = size - 1;
  if (n) sceClibMemcpy(dst, c->s, n);
  dst[n] = 0;
}

static void page_row(int64_t rowid, db_col *c, int n, void *ud) {
  if (n >= 2 && page_count < 64) { pages[page_count].id = (int)rowid; pages[page_count].no = (int)c[1].i; page_count++; }
}

// tbl_appinfo_icon: pageId, pos, iconPath, title, type, command, titleId, ...
static void icon_row(int64_t rowid, db_col *c, int n, void *ud) {
  if (n < 7 || app_count >= MAX_APPS || c[6].type != 2 || c[6].len < 4 || c[4].i != 0) return;
  app_t *a = &apps[app_count];
  sceClibMemset(a, 0, sizeof(*a));
  a->tab = sceClibMemcmp(c[6].s, "NPXS", 4) ? TAB_GAMES : TAB_MEDIA;
  copy_col(a->id, sizeof(a->id), &c[6]);
  copy_col(a->title, sizeof(a->title), &c[3]);
  copy_col(a->icon, sizeof(a->icon), &c[2]);
  a->page = (int)c[0].i;
  a->pos = (int)c[1].i;
  app_count++;
}

// tbl_uri: titleId, flag, scheme, hostpath. System apps open through their scheme ("music:"),
// not psgm:play (that gives C2-12570-5). Flag-0 schemes first; they are the app's own.
static void uri_row(int64_t rowid, db_col *c, int n, void *ud) {
  if (n < 3 || c[0].type != 2 || c[2].type != 2) return;
  for (int i = 0; i < app_count; i++) {
    app_t *a = &apps[i];
    if ((int)sceClibStrnlen(a->id, 16) != c[0].len || sceClibMemcmp(a->id, c[0].s, c[0].len)) continue;
    // keep the first flag-0 scheme (Photos has photo: then camera:); flag-1 ones only as a fallback
    if (a->scheme[0] && (a->scheme_flag == 0 || c[1].i != 0)) continue;
    copy_col(a->scheme, sizeof(a->scheme), &c[2]);
    a->scheme_flag = (int)c[1].i;
  }
}

// tbl_appinfo: (titleId, key, val); key 281125600 is the app's trophy (NP communication) id.
static void np_row(int64_t rowid, db_col *c, int n, void *ud) {
  if (n < 3 || c[1].i != 281125600 || c[0].type != 2 || c[2].type != 2) return;
  for (int i = 0; i < app_count; i++)
    if ((int)sceClibStrnlen(apps[i].id, 16) == c[0].len && !sceClibMemcmp(apps[i].id, c[0].s, c[0].len))
      copy_col(apps[i].np, sizeof(apps[i].np), &c[2]);
}

// Titles compared loosely: lower case letters and digits only ("Borderlands™ 2" = "borderlands2").
static void squash(char *dst, int size, const char *src, int len) {
  int n = 0;
  for (int i = 0; i < len && n < size - 1; i++) {
    char ch = src[i];
    if (ch >= 'A' && ch <= 'Z') ch += 32;
    if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) dst[n++] = ch;
  }
  dst[n] = 0;
}
static int first_word(const char *s, char *w, int size) {
  int n = 0;
  while (s[n] && s[n] != ' ' && s[n] != ':' && n < size - 1) { w[n] = s[n]; n++; }
  w[n] = 0;
  return n;
}

// ur0:user/00/trophy/db/trophy_local.db, tbl_trophy_title: npcommid (3), progress (13),
// unlocked_trophy_num (14), trophy_num (31), title (42). Matched by NP id, else by title.
static void trophy_row(int64_t rowid, db_col *c, int n, void *ud) {
  if (n < 43 || c[3].type != 2) return;
  char tt[64], tw[24];
  squash(tt, sizeof(tt), c[42].type == 2 ? c[42].s : "", c[42].type == 2 ? c[42].len : 0);
  char tl[96];
  copy_col(tl, sizeof(tl), &c[42]);
  first_word(tl, tw, sizeof(tw));
  for (int i = 0; i < app_count; i++) {
    app_t *a = &apps[i];
    int match = a->np[0] && (int)sceClibStrnlen(a->np, 16) == c[3].len && !sceClibMemcmp(a->np, c[3].s, c[3].len);
    if (!match && a->tab == TAB_GAMES) {
      char at[64], aw[24];
      squash(at, sizeof(at), a->title, sceClibStrnlen(a->title, 64));
      first_word(a->title, aw, sizeof(aw));
      match = at[0] && !sceClibStrcmp(at, tt);
      if (!match && sceClibStrnlen(aw, 24) >= 5) {  // "Jetpack Deluxe" / "Jetpack Joyride Deluxe"
        char a1[24], t1[24];
        squash(a1, sizeof(a1), aw, sceClibStrnlen(aw, 24));
        squash(t1, sizeof(t1), tw, sceClibStrnlen(tw, 24));
        match = a1[0] && !sceClibStrcmp(a1, t1);
      }
    }
    if (match) { a->trophy_progress = (int)c[13].i; a->trophy_got = (int)c[14].i; a->trophy_total = (int)c[31].i; }
  }
}

// Last played: kept by us (ux0:data/mkd-ps5shell/played.txt, "<titleid> <tick>" per line).
#define PLAYED_FILE "ux0:data/mkd-ps5shell/played.txt"
static void load_played(void) {
  static char buf[4096];
  SceUID fd = sceIoOpen(PLAYED_FILE, SCE_O_RDONLY, 0);
  if (fd < 0) return;
  int n = sceIoRead(fd, buf, sizeof(buf) - 1);
  sceIoClose(fd);
  if (n <= 0) return;
  buf[n] = 0;
  for (char *line = buf; *line; ) {
    char *end = line;
    while (*end && *end != '\n') end++;
    char id[16] = { 0 };
    int k = 0;
    while (line + k < end && line[k] != ' ' && k < 15) { id[k] = line[k]; k++; }
    uint64_t tick = 0;
    for (char *q = line + k + 1; q < end && *q >= '0' && *q <= '9'; q++) tick = tick * 10 + (*q - '0');
    for (int i = 0; i < app_count; i++) if (!sceClibStrcmp(apps[i].id, id)) apps[i].last_played = tick;
    line = *end ? end + 1 : end;
  }
}

static void save_played(void) {
  static char buf[4096];
  int n = 0;
  for (int i = 0; i < app_count && n < (int)sizeof(buf) - 48; i++)
    if (apps[i].last_played) n += sceClibSnprintf(buf + n, sizeof(buf) - n, "%s %llu\n", apps[i].id, (unsigned long long)apps[i].last_played);
  sceIoMkdir("ux0:data/mkd-ps5shell", 0777);
  SceUID fd = sceIoOpen(PLAYED_FILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
  if (fd < 0) return;
  sceIoWrite(fd, buf, n);
  sceIoClose(fd);
}

static appdb db;
static void load_apps(void) {
  int r = db_open(&db, "ur0:shell/db/app.db");
  if (r < 0) { log_line("apps: can't open app.db (0x%08X)\n", r); return; }
  int pr = db_table_root(&db, "tbl_appinfo_page"), ir = db_table_root(&db, "tbl_appinfo_icon");
  if (pr) db_walk(&db, pr, 0, page_row, 0);
  if (ir) db_walk(&db, ir, 0, icon_row, 0);
  int ur = db_table_root(&db, "tbl_uri");
  if (ur) db_walk(&db, ur, 0, uri_row, 0);
  int ar = db_table_root(&db, "tbl_appinfo");
  if (ar) db_walk(&db, ar, 0, np_row, 0);
  db_close(&db);
  for (int i = 0; i < app_count; i++) apps[i].trophy_progress = -1;
  int trophies = 0;
  if (db_open(&db, "ur0:user/00/trophy/db/trophy_local.db") >= 0) {
    int tr = db_table_root(&db, "tbl_trophy_title");
    if (tr) db_walk(&db, tr, 0, trophy_row, 0);
    db_close(&db);
    for (int i = 0; i < app_count; i++) trophies += apps[i].trophy_progress >= 0;
  }
  load_played();
  if (app_count < MAX_APPS) {  // the Game Library tile
    app_t *l = &apps[app_count];
    sceClibMemset(l, 0, sizeof(*l));
    sceClibStrncpy(l->id, "LIBRARY", 15);
    sceClibStrncpy(l->title, "Game Library", 63);
    l->tab = TAB_GAMES;
    l->library = 1;
    l->trophy_progress = -1;
    library_index = app_count++;
  }
  for (int i = 0; i < app_count; i++) {  // a few without a usable scheme
    if (!sceClibStrcmp(apps[i].id, "NPXS10015")) sceClibStrncpy(apps[i].scheme, "settings_dlg", 23);
    if (!sceClibStrcmp(apps[i].id, "NPXS10003")) sceClibStrncpy(apps[i].scheme, "http", 23);
  }
  for (int i = 0; i < app_count; i++)  // page id -> page number
    for (int p = 0; p < page_count; p++)
      if (pages[p].id == apps[i].page) { apps[i].page = pages[p].no; break; }
  for (int i = 1; i < app_count; i++)  // insertion sort by (page, pos)
    for (int j = i; j > 0 && (apps[j - 1].page > apps[j].page || (apps[j - 1].page == apps[j].page && apps[j - 1].pos > apps[j].pos)); j--) {
      app_t t = apps[j]; apps[j] = apps[j - 1]; apps[j - 1] = t;
    }
  int media = 0;
  for (int i = 0; i < app_count; i++) media += apps[i].tab == TAB_MEDIA;
  log_line("apps: %d games, %d media from app.db (%d pages), %d with trophies\n", app_count - media, media, page_count, trophies);
}

// Pictures go in PAF's default surface pool (~34 KB per icon), shared with the shell, so only a
// few icons stay loaded. Our own pool (GraphMem::AllocOSMemory, even 640 KB of video memory)
// crashed the shell during startup, and PAF crashes rather than failing when a pool is full.
static void *icon_pool;
#define RADIUS 0.15f              // corner radius as a share of the box size

// A picture from memory, the way SceShell loads them: Surface::Load(pool, buffer, LoadOption).
static void *load_surface(void *buf, int size, int *error) {
  static uint8_t option[0x100] __attribute__((aligned(8)));  // paf::graph::Surface::LoadOption
  sceClibMemset(option, 0, sizeof(option));
  option[0x68] = 1;                         // as SceShell sets it
  *(uint32_t *)(option + 0x6C) = 1;
  *(uint32_t *)(option + 0x84) = 0xFFFFFFFF;
  void *surface = 0;
  paf_surface_load(&surface, icon_pool, buf, size, option);
  if (error) *error = *(int32_t *)(option + 0x0C);
  return surface;
}

// The widget's virtual SetTexture(intrusive_ptr<Surface> const&) at vtable +0x100 (as SceShell
// calls it); NULL drops the texture, freeing its memory.
static void set_texture(void *widget, void *surface) {
  void **vtable = *(void ***)widget;
  ((int (*)(void *, void **))vtable[0x100 / 4])(widget, &surface);
}

// The icon path from app.db (ur0:appmeta/<id>/icon0.png: the shell's readable copies;
// ux0:app/<id>/sce_sys is encrypted for retail games).
static uint8_t icon_buf[192 * 1024];
#define TILE_BG_R 0x1C  // what non-square icons get filled with (PS5-like dark tile)
#define TILE_BG_G 0x1E
#define TILE_BG_B 0x24
// Rounds an icon in its texture: PAF keeps icons as 128x128 8-bit paletted linear textures
// (P8_ABGR), so a palette entry the icon doesn't use becomes fully transparent and the pixels
// outside the rounded corners point at it. Then no corner masks are needed, over any background.
static int round_texture_r(void *surface, float radius);
static int round_texture(void *surface) { return round_texture_r(surface, RADIUS); }
static int round_texture_r(void *surface, float radius) {
  const SceGxmTexture *tex = paf_surface_raw_texture(surface);
  if (!tex) return 0;
  uint32_t fmt = sceGxmTextureGetFormat(tex);
  if ((fmt & 0x9F000000) != SCE_GXM_TEXTURE_BASE_FORMAT_P8 || sceGxmTextureGetType(tex) != SCE_GXM_TEXTURE_LINEAR) return 0;
  int w = sceGxmTextureGetWidth(tex), h = sceGxmTextureGetHeight(tex);
  int stride = (w + 7) & ~7;  // linear P8 rows are 8-pixel aligned
  uint8_t *px = sceGxmTextureGetData(tex);
  uint32_t *pal = sceGxmTextureGetPalette(tex);
  if (!px || !pal || w < 16 || h < 16) return 0;
  // Icons that aren't square (round artwork on a transparent background): blend every partly
  // transparent colour onto the tile colour, so each icon becomes a full square first.
  for (int i = 0; i < 256; i++) {
    uint32_t c = pal[i], a = c >> 24;
    if (a == 255) continue;
    uint32_t r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
    r = (r * a + TILE_BG_R * (255 - a)) / 255;
    g = (g * a + TILE_BG_G * (255 - a)) / 255;
    b = (b * a + TILE_BG_B * (255 - a)) / 255;
    pal[i] = 0xFF000000u | (b << 16) | (g << 8) | r;
  }
  static uint16_t used[256];
  sceClibMemset(used, 0, sizeof(used));
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) used[px[y * stride + x]]++;
  int clear = -1;
  for (int i = 255; i >= 0 && clear < 0; i--) if (!used[i]) clear = i;  // an unused entry
  if (clear < 0) {
    // All 256 colours used: merge the two closest colours (no visible change) to free one.
    int best = 0x7FFFFFFF, keep = 0, drop = 1;
    for (int i = 0; i < 256; i++)
      for (int j = i + 1; j < 256; j++) {
        int dr = (int)(pal[i] & 0xFF) - (int)(pal[j] & 0xFF);
        int dg = (int)((pal[i] >> 8) & 0xFF) - (int)((pal[j] >> 8) & 0xFF);
        int db = (int)((pal[i] >> 16) & 0xFF) - (int)((pal[j] >> 16) & 0xFF);
        int d = dr * dr + dg * dg + db * db;
        if (d < best) { best = d; keep = used[i] >= used[j] ? i : j; drop = keep == i ? j : i; }
      }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (px[y * stride + x] == drop) px[y * stride + x] = keep;
    clear = drop;
  }
  pal[clear] = 0;
  float r = w * radius;
  for (int y = 0; y < (int)r + 1 && y < h / 2; y++)
    for (int x = 0; x < (int)r + 1 && x < w / 2; x++) {
      float dx = r - x - 0.5f, dy = r - y - 0.5f;
      if (dx <= 0 || dy <= 0 || dx * dx + dy * dy <= r * r) continue;
      px[y * stride + x] = px[y * stride + (w - 1 - x)] = clear;
      px[(h - 1 - y) * stride + x] = px[(h - 1 - y) * stride + (w - 1 - x)] = clear;
    }
  return 1;
}

// Our own pictures win: ux0:data/mkd-ps5shell/icons/<titleid>.png (128x128, 8-bit paletted,
// made by tools/assets.py on the PC) before the shell's icon.
#define ASSET_DIR "ux0:data/mkd-ps5shell"
// Recolours a texture of a shell plugin's own resources in place (it's shared by every widget
// that uses it), for things whose widgets we can't reach: the power dialog's buttons, the
// spinner. Works on paletted textures (the palette) and 32-bit ones (the pixels).
#define RECOLOR_DARK 0   // grey ramp, PS5 dark buttons
#define RECOLOR_BLUE 1   // PlayStation blue ramp
#define RECOLOR_WHITE 2  // white, keeping the shape (alpha)
static uint32_t recolor_px(uint32_t c, int mode) {  // ABGR in memory: A<<24 | B<<16 | G<<8 | R
  uint32_t a = c >> 24, r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
  uint32_t l = (r * 77 + g * 151 + b * 28) >> 8;
  if (mode == RECOLOR_WHITE) r = g = b = 255;
  else if (mode == RECOLOR_DARK) { r = g = 36 + l * 30 / 255; b = r + 6; }
  else { r = l * 10 / 255; g = 60 + l * 80 / 255; b = 150 + l * 90 / 255; }
  return a << 24 | b << 16 | g << 8 | r;
}
static void recolor_texture(void *plugin, uint32_t tex_id, int mode, const char *what) {
  void *surface = 0;
  paf_idparam id = idparam(tex_id);
  if (plugin) paf_plugin_get_texture(&surface, plugin, &id);
  if (!surface) { log_line("recolor %s: texture 0x%08X not found\n", what, tex_id); return; }
  const SceGxmTexture *tex = paf_surface_raw_texture(surface);
  uint32_t fmt = tex ? sceGxmTextureGetFormat(tex) : 0, base = fmt & 0x9F000000;
  int w = tex ? sceGxmTextureGetWidth(tex) : 0, h = tex ? sceGxmTextureGetHeight(tex) : 0;
  int done = 0;
  if (tex && (base == SCE_GXM_TEXTURE_BASE_FORMAT_P8 || base == SCE_GXM_TEXTURE_BASE_FORMAT_P4)) {
    uint32_t *pal = sceGxmTextureGetPalette(tex);
    int n = base == SCE_GXM_TEXTURE_BASE_FORMAT_P8 ? 256 : 16;
    if (pal) { for (int i = 0; i < n; i++) pal[i] = recolor_px(pal[i], mode); done = 1; }
  } else if (tex && base == SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8U8) {
    uint32_t *px = sceGxmTextureGetData(tex);
    int stride = sceGxmTextureGetType(tex) == SCE_GXM_TEXTURE_LINEAR_STRIDED ? (int)sceGxmTextureGetStride(tex) / 4 : w;
    if (px) { for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) px[y * stride + x] = recolor_px(px[y * stride + x], mode); done = 1; }
  }
  log_line("recolor %s: 0x%08X format 0x%08X %dx%d -> %s\n", what, tex_id, fmt, w, h, done ? "done" : "not a format we change");
  paf_surface_release(surface);
}

static int load_icon(void *tile, const app_t *a, int *rounded) {
  if (a->library) {
    int err = 0;
    void *surface = load_surface(library_png, sizeof(library_png), &err);
    if (!surface) return err ? err : -2;
    *rounded = round_texture(surface);
    set_texture(tile, surface);
    paf_surface_release(surface);
    return 0;
  }
  char own[64];
  sceClibSnprintf(own, sizeof(own), ASSET_DIR "/icons/%s.png", a->id);
  SceUID fd = sceIoOpen(own, SCE_O_RDONLY, 0);
  if (fd < 0) fd = sceIoOpen(a->icon, SCE_O_RDONLY, 0);
  if (fd < 0) return fd;
  int n = sceIoRead(fd, icon_buf, sizeof(icon_buf));
  sceIoClose(fd);
  if (n <= 0 || n >= (int)sizeof(icon_buf)) return -1;
  int err = 0;
  void *surface = load_surface(icon_buf, n, &err);
  if (!surface) return err ? err : -2;
  *rounded = round_texture(surface);
  set_texture(tile, surface);
  paf_surface_release(surface);
  return 0;
}

// ---------- home screen layout (PS5 home, scaled to 960x544) ----------
#define TAB_GAMES_X 78.0f         // top bar tabs: centres and width (labels are centred in them)
#define TAB_MEDIA_X 176.0f
#define TAB_W 92.0f
#define AVATAR_X 692.0f           // top bar: profile picture left of the gear
#define AVATAR_S 28.0f
#define GEAR_X 732.0f             // top bar: settings gear left of the battery
#define GEAR_Y 15.0f
#define GEAR_S 24.0f
#define TILE 80.0f                // unselected game tile
#define TILE_SEL 128.0f           // selected tile (the icons' own resolution)
#define GAP 7.0f
#define ROW_TOP 64.0f             // top edge of the row, from the top of the screen
#define ROW_LEFT 25.0f            // left edge of the first visible tile
#define FIRST_SLOTS 5             // the selection moves right this far before the row scrolls
#define BORDER 4.0f               // white frame around the selected tile, per side
#define EASE 0.3f                 // share of the remaining distance moved per frame (~150 ms)
#define BG_R 0.03f
#define BG_G 0.06f
#define BG_B 0.13f
#define PLACEHOLDER 0.18f, 0.22f, 0.32f, 1.0f
#define HUB_LEFT 85.0f            // game title / Play button column
#define HUB_TITLE_TOP 280.0f
#define META_TOP 322.0f          // "Last played ..." under the title
#define PLAY_TOP 364.0f
#define CARD_LEFT 610.0f         // trophy card on the right
#define CARD_TOP 282.0f
#define CARD_W 300.0f
#define CARD_PAD 26.0f
#define CARD_H 156.0f
#define PLAY_W 176.0f
#define PLAY_H 46.0f
#define MORE_W 60.0f
#define BUTTON_GAP 14.0f
#define TEXT_BUTTON 0x8ADBC76E      // livearea_plugin.rco: 20 px bold, centred both ways

static void *home_plugin, *home_scene, *art, *art_dim;
static int art_shown;
#define ICON_START_FRAME 300      // ~5 s: loading during shell startup was part of the crashes
static int frames;
static void *tiles[MAX_APPS];
static void *label_text, *title_text, *clock_text, *battery_text, *play_text, *more_text, *meta_text;
static void *card_head, *card_pct, *card_count, *gear_widget, *avatar_widget;
static char online_id[20];

static void *tab_text[2];
static uint8_t icon_state[MAX_APPS];  // 0 not loaded, 1 loaded, 2 failed (no icon)
static uint8_t icon_rounded[MAX_APPS];  // rounded in the texture: no corner masks needed
static int built;
// The current tab's apps (indices into apps[]) in row order; `selected` and `first_visible` are
// positions in this list, remembered per tab.
static int tab, tab_list[MAX_APPS], tab_len, tab_selected[2], tab_first[2];
static int selected, first_visible;

// Games: the most recently played first (then the rest in bubble order), the first ROW_GAMES of
// them, then the Game Library tile. The library itself shows every game in a grid. Media: all.
#define ROW_GAMES 11
static int library_mode;

static void fill_tab(void) {
  tab_len = 0;
  for (int i = 0; i < app_count; i++) if (apps[i].tab == tab && !apps[i].library) tab_list[tab_len++] = i;
  if (tab != TAB_GAMES) return;
  for (int i = 1; i < tab_len; i++)  // stable: by last played, newest first
    for (int j = i; j > 0 && apps[tab_list[j]].last_played > apps[tab_list[j - 1]].last_played; j--) {
      int t = tab_list[j]; tab_list[j] = tab_list[j - 1]; tab_list[j - 1] = t;
    }
  if (library_mode) return;
  if (tab_len > ROW_GAMES) tab_len = ROW_GAMES;
  if (library_index >= 0) tab_list[tab_len++] = library_index;
}

// Animation: each tile (and the frame) eases from where it is toward where it should be.
// Boxes are centres in PAF coordinates plus a size.
typedef struct { float x, y, s; } box;
static box cur[MAX_APPS], target[MAX_APPS], frame_cur, frame_target;
static int placed[MAX_APPS];

// Where row position k goes (apps of the other tab are parked off screen).
#define GRID_COLS 7
#define GRID_TILE 104.0f
#define GRID_GAP 18.0f
#define GRID_LEFT 38.0f
#define GRID_TOP 74.0f
static int grid_first_row;
static box tile_target(int k) {
  if (library_mode) {  // two rows of the grid on screen; the selected tile a bit bigger
    int row = k / GRID_COLS, col = k % GRID_COLS;
    float s = k == selected ? GRID_TILE + 12 : GRID_TILE;
    float cx = GRID_LEFT + col * (GRID_TILE + GRID_GAP) + GRID_TILE / 2;
    float cy = GRID_TOP + (row - grid_first_row) * (GRID_TILE + GRID_GAP + 26) + GRID_TILE / 2;
    box b = { SX(cx), SY(cy), s };
    return b;
  }
  float left = ROW_LEFT + (k - first_visible) * (TILE + GAP) + (k > selected ? TILE_SEL - TILE : 0.0f);
  float s = k == selected ? TILE_SEL : TILE;
  box b = { SX(left + s / 2.0f), SY(ROW_TOP + s / 2.0f), s };  // tops line up
  return b;
}

static void update_hub(const app_t *a);
// Running apps (title ids), refreshed every half second: a marker under their tile, and "Resume".
static char running_id[4][16];
static int running_n;
// The indicator shows its bar again by itself (it animates it in), so it's also moved off screen
// and re-hidden every half second.
static void *status_bar;
static void hide_status_bar(void) {
  if (!status_bar) return;
  paf_widget_set_show_alpha(status_bar, 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  paf_v4 far = { 0, 2000.0f, 0, 0 };
  paf_widget_set_pos(status_bar, &far, 0, ANIM_MOVE, 0, 0.0f, 0, 0);
}

static int is_running(const app_t *a) {
  for (int i = 0; i < running_n; i++) if (!sceClibStrcmp(running_id[i], a->id)) return 1;
  return 0;
}
static void show_selection(void) {
  if (!tab_len) return;
  const app_t *a = &apps[tab_list[selected]];
  if (label_text) set_text(label_text, a->title);
  if (title_text) set_text(title_text, a->title);
  if (play_text) set_text(play_text, a->library ? "Open" : is_running(a) ? "Resume" : tab == TAB_GAMES ? "Play" : "Open");
  update_hub(a);
  // the name sits under the selected tile
  float left = ROW_LEFT + (selected - first_visible) * (TILE + GAP);
  if (library_mode) {
    box b = tile_target(selected);
    if (label_text) set_pos(label_text, b.x - (GRID_TILE + 12) / 2 + 110.0f - 20.0f, b.y - b.s / 2 - 16.0f);
  } else if (label_text) set_pos(label_text, SX(left + 110.0f), SY(ROW_TOP + TILE_SEL + 18.0f));
}

static void retarget(void) {
  if (!tab_len) return;
  if (library_mode) {
    int row = selected / GRID_COLS;
    if (row < grid_first_row) grid_first_row = row;
    if (row > grid_first_row + 1) grid_first_row = row - 1;
    first_visible = grid_first_row * GRID_COLS;  // (icons load around here)
  }
  if (!library_mode && selected < first_visible) first_visible = selected;
  if (!library_mode && selected > first_visible + FIRST_SLOTS) first_visible = selected - FIRST_SLOTS;
  for (int i = 0; i < app_count; i++) { target[i].x = -2000.0f; target[i].y = 0; target[i].s = TILE; }
  for (int k = 0; k < tab_len; k++) target[tab_list[k]] = tile_target(k);
  frame_target = target[tab_list[selected]];
  frame_target.s += 2.0f * BORDER;
  show_selection();
}

static float ease(float from, float to) {
  float d = to - from;
  return (d > -0.5f && d < 0.5f) ? to : from + d * EASE;
}

static int on_screen(box b) { return b.x + b.s / 2.0f > -560.0f && b.x - b.s / 2.0f < 560.0f; }

// Rounded corners: four corner masks per visible box, tinted to the colour behind it (PAF planes
// can't round themselves). Masks are reassigned every frame to whichever boxes are on screen.
#define MASK_SLOTS 20
#define MASK_ALL MASK_SLOTS
static void *mask_surface[4];
static int masks_ready;  // masks stay hidden until textured, or they show as solid squares
static void *masks[MASK_ALL][4];

// Masks for a w x h box centred at (x, y) in PAF coordinates.
static void place_masks_rect(int slot, float x, float y, float w, float h, float rad, float r, float g, float b) {
  static const float sx[4] = { -1, 1, -1, 1 }, sy[4] = { 1, 1, -1, -1 };  // tl tr bl br, y up
  for (int c = 0; c < 4; c++) {
    void *m = masks[slot][c];
    if (!m) continue;
    set_size(m, rad, rad);
    set_pos(m, x + sx[c] * (w / 2.0f - rad / 2.0f), y + sy[c] * (h / 2.0f - rad / 2.0f));
    set_color(m, r, g, b, 1.0f);
  }
}
static void place_masks(int slot, box b, float r, float g, float bl) { place_masks_rect(slot, b.x, b.y, b.s, b.s, b.s * RADIUS, r, g, bl); }

static void hide_masks(int slot) {
  for (int c = 0; c < 4; c++) if (masks[slot][c]) set_pos(masks[slot][c], -2000.0f, 0);
}

// Rounded rectangles that don't depend on what's behind them (so they work over pictures): a
// horizontal and a vertical rect plus a circle in each corner, all one colour. Circles stay hidden
// until the circle texture is loaded (an untextured plane is a square).
// Pieces: a middle band, top and bottom strips, and four quarter discs; nothing overlaps, so a
// translucent colour stays even. The quarter discs stay hidden until their textures are loaded.
typedef struct { void *mid, *top, *bot, *c[4]; int shown; } rrect;
#define MAX_RRECTS 14
static rrect *rrects[MAX_RRECTS];
static int rrect_count;
static void *circle_surface, *qdisc_surface[4];

static void rr_make(rrect *r, void *plugin, void *scene, int n, float cr, float cg, float cb, float ca) {
  r->mid = make_plane(plugin, scene, MKD_ID(0x500 + n * 8));
  r->top = make_plane(plugin, scene, MKD_ID(0x501 + n * 8));
  r->bot = make_plane(plugin, scene, MKD_ID(0x502 + n * 8));
  for (int i = 0; i < 4; i++) r->c[i] = make_plane(plugin, scene, MKD_ID(0x503 + n * 8 + i));
  void *all[7] = { r->mid, r->top, r->bot, r->c[0], r->c[1], r->c[2], r->c[3] };
  for (int i = 0; i < 7; i++) if (all[i]) set_color(all[i], cr, cg, cb, ca);
  for (int i = 0; i < 4; i++) if (r->c[i]) paf_widget_set_show_alpha(r->c[i], 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  r->shown = 1;
  if (rrect_count < MAX_RRECTS) rrects[rrect_count++] = r;
}

static void rr_alpha(rrect *r, int on) {
  r->shown = on;
  void *rects[3] = { r->mid, r->top, r->bot };
  for (int i = 0; i < 3; i++) if (rects[i]) paf_widget_set_show_alpha(rects[i], on ? 1.0f : 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  for (int i = 0; i < 4; i++) if (r->c[i]) paf_widget_set_show_alpha(r->c[i], on && qdisc_surface[i] ? 1.0f : 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
}

static void rr_color(rrect *r, float cr, float cg, float cb, float ca) {
  void *all[7] = { r->mid, r->top, r->bot, r->c[0], r->c[1], r->c[2], r->c[3] };
  for (int i = 0; i < 7; i++) if (all[i]) set_color(all[i], cr, cg, cb, ca);
}

// A w x h box centred at (x, y) in PAF coordinates with corner radius rad.
static void rr_place(rrect *r, float x, float y, float w, float h, float rad) {
  if (rad > w / 2) rad = w / 2;
  if (rad > h / 2) rad = h / 2;
  if (r->mid) { set_size(r->mid, w, h - 2 * rad); set_pos(r->mid, x, y); }
  if (r->top) { set_size(r->top, w - 2 * rad, rad); set_pos(r->top, x, y + h / 2 - rad / 2); }
  if (r->bot) { set_size(r->bot, w - 2 * rad, rad); set_pos(r->bot, x, y - h / 2 + rad / 2); }
  static const float sx[4] = { -1, 1, -1, 1 }, sy[4] = { 1, 1, -1, -1 };  // tl tr bl br
  for (int i = 0; i < 4; i++)
    if (r->c[i]) { set_size(r->c[i], rad, rad); set_pos(r->c[i], x + sx[i] * (w / 2 - rad / 2), y + sy[i] * (h / 2 - rad / 2)); }
}

static rrect play_rr, more_rr, card_rr, bar_rr, fill_rr, mark_rr[2];

// Controller focus: the row, or the Play / "..." buttons below it (down / up to move between).
#define FOCUS_ROW 0
#define FOCUS_BUTTONS 1
#define FOCUS_TOP 2       // the top bar: Games, Media, Settings
static int top_sel;       // 0 Games, 1 Media, 2 Profile, 3 Settings
static rrect top_hl;      // highlight behind the focused top bar item
static int focus, button_sel;  // button_sel: 0 Play, 1 "..."

static void text_alpha(void *w, int on) { if (w) paf_widget_set_show_alpha(w, on ? 1.0f : 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0); }

// "Last played 3 days ago" from our own record.
static void played_text(const app_t *a, char *s, int size) {
  SceRtcTick now;
  if (!a->last_played || sceRtcGetCurrentTick(&now) < 0) { sceClibSnprintf(s, size, a->tab == TAB_GAMES ? "Not played yet" : "Not opened yet"); return; }
  uint64_t mins = (now.tick - a->last_played) / 60000000ull;
  const char *verb = a->tab == TAB_GAMES ? "Last played" : "Last opened";
  if (mins < 2) sceClibSnprintf(s, size, "%s just now", verb);
  else if (mins < 60) sceClibSnprintf(s, size, "%s %u minutes ago", verb, (unsigned)mins);
  else if (mins < 120) sceClibSnprintf(s, size, "%s an hour ago", verb);
  else if (mins < 60 * 24) sceClibSnprintf(s, size, "%s %u hours ago", verb, (unsigned)(mins / 60));
  else if (mins < 60 * 48) sceClibSnprintf(s, size, "%s yesterday", verb);
  else sceClibSnprintf(s, size, "%s %u days ago", verb, (unsigned)(mins / 1440));
}

// The game hub under the title: when it was last played, and a trophy card like the PS5's.
static void update_hub(const app_t *a) {
  char s[64];
  // the library grid has no hub; the Game Library tile says how many games there are
  int hub = !library_mode;
  void *hub_w[4] = { title_text, meta_text, play_text, more_text };
  for (int i = 0; i < 4; i++) text_alpha(hub_w[i], hub);
  rr_alpha(&play_rr, hub); rr_alpha(&more_rr, hub && !a->library);
  text_alpha(more_text, hub && !a->library);
  if (a->library) {
    int games = 0;
    for (int i = 0; i < app_count; i++) games += apps[i].tab == TAB_GAMES && !apps[i].library;
    sceClibSnprintf(s, sizeof(s), "%d games", games);
  } else played_text(a, s, sizeof(s));
  if (meta_text) set_text(meta_text, s);
  int has = hub && a->trophy_progress >= 0 && a->trophy_total > 0;
  rr_alpha(&card_rr, has); rr_alpha(&bar_rr, has);
  text_alpha(card_head, has); text_alpha(card_pct, has); text_alpha(card_count, has);
  if (!has) { rr_alpha(&fill_rr, 0); return; }
  sceClibSnprintf(s, sizeof(s), "%d%%", a->trophy_progress);
  if (card_pct) set_text(card_pct, s);
  sceClibSnprintf(s, sizeof(s), "%d of %d trophies earned", a->trophy_got, a->trophy_total);
  if (card_count) set_text(card_count, s);
  float bw = CARD_W - 2 * CARD_PAD, fw = bw * a->trophy_progress / 100.0f;
  if (fw < 10) fw = a->trophy_progress > 0 ? 10 : 0;
  rr_alpha(&fill_rr, fw > 0);
  if (fw > 0) rr_place(&fill_rr, SX(CARD_LEFT + CARD_PAD + fw / 2), SY(CARD_TOP + 104), fw, 10, 5);
}

// The selection frame: a ring (4 thin edges + 4 quarter-ring corners), so nothing is drawn behind
// the selected icon and its rounded corners stay visible.
static void *frame_edge[4], *frame_corner[4];
static void *ring_surface[4];

static void frame_make(void *plugin, void *scene) {
  for (int i = 0; i < 4; i++) {
    frame_edge[i] = make_plane(plugin, scene, MKD_ID(0x5C0 + i));
    if (frame_edge[i]) set_color(frame_edge[i], 1, 1, 1, 1);
    frame_corner[i] = make_plane(plugin, scene, MKD_ID(0x5C4 + i));
    if (frame_corner[i]) { set_color(frame_corner[i], 1, 1, 1, 1); paf_widget_set_show_alpha(frame_corner[i], 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0); }
  }
}

// Outer size `size` centred at (x, y); corner radius rad (outer), thickness rad * RING_THICKNESS.
static void frame_place(float x, float y, float size, float rad) {
  float t = rad * RING_THICKNESS, half = size / 2, len = size - 2 * rad;
  if (frame_edge[0]) { set_size(frame_edge[0], len, t); set_pos(frame_edge[0], x, y + half - t / 2); }  // top
  if (frame_edge[1]) { set_size(frame_edge[1], len, t); set_pos(frame_edge[1], x, y - half + t / 2); }  // bottom
  if (frame_edge[2]) { set_size(frame_edge[2], t, len); set_pos(frame_edge[2], x - half + t / 2, y); }  // left
  if (frame_edge[3]) { set_size(frame_edge[3], t, len); set_pos(frame_edge[3], x + half - t / 2, y); }  // right
  static const float sx[4] = { -1, 1, -1, 1 }, sy[4] = { 1, 1, -1, -1 };  // tl tr bl br
  for (int i = 0; i < 4; i++)
    if (frame_corner[i]) { set_size(frame_corner[i], rad, rad); set_pos(frame_corner[i], x + sx[i] * (half - rad / 2), y + sy[i] * (half - rad / 2)); }
}

// The focused button is white with dark text; the other one is dark and see-through. With the row
// focused, Play still looks like the default action.
static void style_buttons(void) {
  int play_on = focus == FOCUS_ROW || button_sel == 0;
  int more_on = focus == FOCUS_BUTTONS && button_sel == 1;
  rr_color(&play_rr, play_on ? 0.95f : 0.16f, play_on ? 0.95f : 0.17f, play_on ? 0.97f : 0.21f, play_on ? 1.0f : 0.75f);
  rr_color(&more_rr, more_on ? 0.95f : 0.16f, more_on ? 0.95f : 0.17f, more_on ? 0.97f : 0.21f, more_on ? 1.0f : 0.75f);
  if (play_text) { if (play_on) set_color(play_text, 0.05f, 0.06f, 0.10f, 1); else set_color(play_text, 1, 1, 1, 1); }
  if (more_text) { if (more_on) set_color(more_text, 0.05f, 0.06f, 0.10f, 1); else set_color(more_text, 1, 1, 1, 1); }
  // the top bar: a soft pill behind the focused item
  static const float top_x[4] = { TAB_GAMES_X, TAB_MEDIA_X, AVATAR_X + AVATAR_S / 2, GEAR_X + GEAR_S / 2 }, top_w[4] = { TAB_W, TAB_W, 40, 40 };
  if (focus == FOCUS_TOP) {
    rr_alpha(&top_hl, 1);
    rr_place(&top_hl, SX(top_x[top_sel]), SY(31), top_w[top_sel], 34, 17);
  } else if (top_hl.shown) rr_alpha(&top_hl, 0);
  // the white frame marks the row's selection only while the row has focus
  for (int i = 0; i < 4; i++) {
    if (frame_edge[i]) paf_widget_set_show_alpha(frame_edge[i], focus == FOCUS_ROW ? 1.0f : 0.25f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
    if (frame_corner[i] && ring_surface[i]) paf_widget_set_show_alpha(frame_corner[i], focus == FOCUS_ROW ? 1.0f : 0.25f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  }
}


static void animate(void) {
  int slot = 0;
  for (int i = 0; i < app_count; i++) {
    if (!tiles[i]) continue;
    box was = cur[i];
    cur[i].x = ease(cur[i].x, target[i].x);
    cur[i].y = ease(cur[i].y, target[i].y);
    cur[i].s = ease(cur[i].s, target[i].s);
    int visible = on_screen(cur[i]);
    if (visible || on_screen(was) || !placed[i]) {
      set_size(tiles[i], cur[i].s, cur[i].s);
      set_pos(tiles[i], visible ? cur[i].x : -2000.0f, cur[i].y);
      placed[i] = 1;
    }
    // the selected tile's corners blend into the white frame, the others into the background
    if (visible && slot < MASK_SLOTS && masks_ready) {
      if (icon_rounded[i] && icon_state[i] == 1) continue;
      if (!art_shown) place_masks(slot++, cur[i], BG_R, BG_G, BG_B);  // tinted to the plain background
    }
  }
  while (slot < MASK_SLOTS) hide_masks(slot++);

  frame_cur.x = ease(frame_cur.x, frame_target.x);
  frame_cur.y = ease(frame_cur.y, frame_target.y);
  frame_cur.s = ease(frame_cur.s, frame_target.s);
  frame_place(frame_cur.x, frame_cur.y, frame_cur.s, (frame_cur.s - 2 * BORDER) * RADIUS + BORDER);
  // a short bar under each running app's tile, like the PS5
  int m = 0;
  for (int i = 0; i < app_count && m < 2; i++)
    if (apps[i].tab == tab && is_running(&apps[i]) && on_screen(cur[i])) {
      rr_alpha(&mark_rr[m], 1);
      rr_place(&mark_rr[m], cur[i].x, cur[i].y - cur[i].s / 2 - 10, 22, 4, 2);
      m++;
    }
  for (; m < 2; m++) if (mark_rr[m].shown) rr_alpha(&mark_rr[m], 0);
}

// Which row position a front-touch point (0..1919 x 0..1087, y down) falls on, or -1.
static int tile_at(int tx, int ty) {
  float px = tx / 2.0f - 480.0f, py = 272.0f - ty / 2.0f;
  for (int k = 0; k < tab_len; k++) {
    box b = target[tab_list[k]];
    if (px >= b.x - b.s / 2 && px <= b.x + b.s / 2 && py >= b.y - b.s / 2 && py <= b.y + b.s / 2) return k;
  }
  return -1;
}

// Tabs: "Games" and "Media" in the top bar, switched with L / R (or a tap on the tab).
static int tab_at(int tx, int ty) {
  float x = tx / 2.0f, y = ty / 2.0f;
  if (y > 50) return -1;
  if (x >= TAB_GAMES_X - TAB_W / 2 && x < TAB_GAMES_X + TAB_W / 2) return TAB_GAMES;
  if (x >= TAB_MEDIA_X - TAB_W / 2 && x < TAB_MEDIA_X + TAB_W / 2) return TAB_MEDIA;
  return -1;
}

static int on_more_button(int tx, int ty) {
  float x = tx / 2.0f, y = ty / 2.0f;
  return x >= HUB_LEFT + PLAY_W + BUTTON_GAP && x <= HUB_LEFT + PLAY_W + BUTTON_GAP + MORE_W && y >= PLAY_TOP && y <= PLAY_TOP + PLAY_H;
}

static int on_play_button(int tx, int ty) {
  float x = tx / 2.0f, y = ty / 2.0f;
  return x >= HUB_LEFT && x <= HUB_LEFT + PLAY_W && y >= PLAY_TOP && y <= PLAY_TOP + PLAY_H;
}

static void move_to(int k) {
  if (k < 0 || k >= tab_len || k == selected) return;
  selected = k;
  retarget();
  se(SE_MOVE);
}

// Game Library: the same tiles, laid out as a grid of every game (sorted like the row).
static void set_library(int on) {
  if (on == library_mode) return;
  se(on ? SE_OPEN : SE_CLOSE);
  library_mode = on;
  grid_first_row = 0;
  fill_tab();
  selected = 0;
  if (!on) for (int k = 0; k < tab_len; k++) if (apps[tab_list[k]].library) selected = k;  // back on the tile
  first_visible = selected > FIRST_SLOTS ? selected - FIRST_SLOTS : 0;
  retarget();
  for (int i = 0; i < app_count; i++) placed[i] = 0;
  show_selection();
  focus = FOCUS_ROW;
  style_buttons();
}

static void switch_tab(int t) {
  if (t == tab || t < 0 || t > 1) return;
  se(SE_MOVE);
  if (library_mode) { library_mode = 0; grid_first_row = 0; }
  tab_selected[tab] = selected; tab_first[tab] = first_visible;
  tab = t;
  selected = tab_selected[tab]; first_visible = tab_first[tab];
  fill_tab();
  // tiles come in from where they belong instead of sliding across the screen
  retarget();
  for (int i = 0; i < app_count; i++) { cur[i] = target[i]; placed[i] = 0; }  // re-place all, even off screen
  frame_cur = frame_target;
  for (int i = 0; i < 2; i++)
    if (tab_text[i]) { if (i == tab) set_color(tab_text[i], 1, 1, 1, 1); else set_color(tab_text[i], 0.6f, 0.62f, 0.68f, 1); }
}

// ---------- clock ----------
static int last_minute = -1, last_battery = -1;
static void update_clock(void) {
  SceDateTime t;
  if (clock_text && sceRtcGetCurrentClockLocalTime(&t) >= 0 && t.minute != last_minute) {
    last_minute = t.minute;
    char s[8];
    sceClibSnprintf(s, sizeof(s), "%02d:%02d", t.hour, t.minute);
    set_text(clock_text, s);
  }
  // the Vita's own status bar is hidden, so the battery goes next to the clock
  int pct = scePowerGetBatteryLifePercent(), charging = scePowerIsBatteryCharging() > 0;
  int key = pct * 2 + charging;
  if (battery_text && pct >= 0 && key != last_battery) {
    last_battery = key;
    char s[16];
    sceClibSnprintf(s, sizeof(s), charging ? "%d%% +" : "%d%%", pct);
    set_text(battery_text, s);
  }
}

// ---------- launching ----------
// LiveArea pages and the quick menu mean the home screen isn't in front: no input then. Counted
// from PageOpen/PageClose (games in front don't deliver pad input to the shell at all).
static int livearea_pages, impose_pages;

static int ignore_next_ps;
// An app we started is in front: the shell still receives the buttons pressed in it, so all
// input is ignored until the PS button brings the home screen back (or the app closes).
static int app_in_front, app_front_frames;
static void drop_art(void);
static void set_library(int on);
static void launch_selected(void) {
  if (!tab_len) return;
  if (apps[tab_list[selected]].library) { set_library(1); return; }
  ignore_next_ps = 1;  // the PS press that brings you back from the app isn't for the quick menu
  drop_art();          // the app's LiveArea may need LiveArea's pool, which the art borrows
  const app_t *a = &apps[tab_list[selected]];
  char uri[64];
  if (a->tab == TAB_MEDIA && !sceClibStrcmp(a->scheme, "http")) sceClibSnprintf(uri, sizeof(uri), "http://www.playstation.com/");
  else if (a->tab == TAB_MEDIA && a->scheme[0]) sceClibSnprintf(uri, sizeof(uri), "%s:", a->scheme);
  else sceClibSnprintf(uri, sizeof(uri), "psgm:play?titleid=%s", a->id);
  int r;
  if (a->tab == TAB_MEDIA && !a->scheme[0]) {  // Welcome Park, Friends, PS4 Link, Content Manager...
    r = sceAppMgrLaunchAppByName2ForShell(a->id, NULL, NULL);
    sceClibSnprintf(uri, sizeof(uri), "by name");
  } else r = sceAppMgrLaunchAppByUri(0x20000, uri);  // 0x20000: start it directly, no LiveArea first
  if (r >= 0) { se(SE_START); app_in_front = 1; app_front_frames = 0; }
  SceRtcTick now;
  if (r >= 0 && sceRtcGetCurrentTick(&now) >= 0) {
    int i = tab_list[selected];
    apps[i].last_played = now.tick;
    save_played();
    if (tab == TAB_GAMES) {  // it moves to the front of the row
      if (library_mode) set_library(0);
      fill_tab();
      for (int k = 0; k < tab_len; k++) if (tab_list[k] == i) selected = k;
      retarget();
    }
    show_selection();
  }
  log_line("launch %s (%s): 0x%08X\n", a->id, uri, r);
}

// ---------- the panel (PS button / "..." / Triangle) ----------
// PS4-style: a full-height, see-through panel on the left with category headings; it scrolls when
// the entries don't fit. Opened with the PS button (Quick Menu) or "..." / Triangle (the selected
// app's options). Sliders change with left / right.
#define MENU_QUICK 0
#define MENU_OPTIONS 1
#define MENU_INFO 2
#define MENU_ACTIVITY 3
#define PANEL_W 390.0f
#define PANEL_TOP 74.0f      // first row
#define PANEL_BOTTOM 534.0f
#define PANEL_ITEM 46.0f     // an entry
#define PANEL_HEAD 30.0f     // a category heading
#define PANEL_LINE 36.0f     // an information line
#define PANEL_SLOTS 14       // rows on screen at most
#define PANEL_DIM 0.40f

enum { ROW_HEAD, ROW_ITEM, ROW_LINE };
enum { ACT_NONE, ACT_ACTIVITY, ACT_MUSIC, ACT_MUSIC_VOL, ACT_SYS_VOL, ACT_BRIGHT, ACT_SOUNDS, ACT_CLOSE, ACT_SETTINGS,
       ACT_REST, ACT_OFF, ACT_RESTART, ACT_PLAY, ACT_INFO };
typedef struct { int kind, action; char label[72]; char value[24]; } prow;
#define MAX_PROWS 40
static prow prows[MAX_PROWS];
static int nprows, psel, pscroll, qm_kind, qm_open;
static void *pn_dim, *pn_bg, *pn_heading, *pn_label[PANEL_SLOTS], *pn_value[PANEL_SLOTS];
static rrect pn_hl;

// Settings of our own (ux0:data/mkd-ps5shell/settings.txt): music on/off and volume, UI sounds.
#define SETTINGS_FILE "ux0:data/mkd-ps5shell/settings.txt"
static int set_music = 1, set_music_vol = 35, set_sounds = 1, set_bright = 60;
static void load_settings(void) {
  char buf[256];
  SceUID fd = sceIoOpen(SETTINGS_FILE, SCE_O_RDONLY, 0);
  if (fd < 0) return;
  int n = sceIoRead(fd, buf, sizeof(buf) - 1);
  sceIoClose(fd);
  if (n <= 0) return;
  buf[n] = 0;
  for (char *p = buf; *p; ) {
    char key[16] = { 0 };
    int k = 0, v = 0;
    while (*p && *p != ' ' && *p != '\n' && k < 15) key[k++] = *p++;
    while (*p == ' ') p++;
    while (*p >= '0' && *p <= '9') v = v * 10 + (*p++ - '0');
    while (*p && *p != '\n') p++;
    if (*p) p++;
    if (!sceClibStrcmp(key, "music")) set_music = v;
    else if (!sceClibStrcmp(key, "musicvol")) set_music_vol = v;
    else if (!sceClibStrcmp(key, "sounds")) set_sounds = v;
    else if (!sceClibStrcmp(key, "bright")) set_bright = v;
  }
}
static void save_settings(void) {
  char buf[128];
  int n = sceClibSnprintf(buf, sizeof(buf), "music %d\nmusicvol %d\nsounds %d\nbright %d\n", set_music, set_music_vol, set_sounds, set_bright);
  sceIoMkdir("ux0:data/mkd-ps5shell", 0777);
  SceUID fd = sceIoOpen(SETTINGS_FILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
  if (fd < 0) return;
  sceIoWrite(fd, buf, n);
  sceIoClose(fd);
}

static int open_settings(void) {
  int r = sceAppMgrLaunchAppByUri(0x20000, "settings_dlg:");
  if (r >= 0) { se(SE_START); drop_art(); ignore_next_ps = 1; app_in_front = 1; app_front_frames = 0; }
  log_line("settings: 0x%08X\n", r);
  return r;
}

static void prow_add(int kind, int action, const char *label, const char *value) {
  if (nprows >= MAX_PROWS) return;
  prow *r = &prows[nprows++];
  r->kind = kind; r->action = action;
  sceClibStrncpy(r->label, label, sizeof(r->label) - 1); r->label[sizeof(r->label) - 1] = 0;
  sceClibStrncpy(r->value, value ? value : "", sizeof(r->value) - 1); r->value[sizeof(r->value) - 1] = 0;
}

static float prow_h(const prow *r) { return r->kind == ROW_HEAD ? PANEL_HEAD : r->kind == ROW_LINE ? PANEL_LINE : PANEL_ITEM; }
static int prow_pickable(int i) { return i >= 0 && i < nprows && prows[i].kind == ROW_ITEM; }

// Values shown on the right of slider / switch entries.
static void prow_values(void) {
  int sys = 0;
  sceAVConfigGetSystemVol(&sys);
  for (int i = 0; i < nprows; i++) {
    prow *r = &prows[i];
    switch (r->action) {
    case ACT_MUSIC: sceClibSnprintf(r->value, sizeof(r->value), set_music ? "On" : "Off"); break;
    case ACT_MUSIC_VOL: sceClibSnprintf(r->value, sizeof(r->value), "%d%%", set_music_vol); break;
    case ACT_SYS_VOL: sceClibSnprintf(r->value, sizeof(r->value), "%d / 30", sys); break;
    case ACT_BRIGHT: sceClibSnprintf(r->value, sizeof(r->value), "%d%%", set_bright); break;
    case ACT_SOUNDS: sceClibSnprintf(r->value, sizeof(r->value), set_sounds ? "On" : "Off"); break;
    }
  }
}

// Draws the rows from pscroll down, as many as fit; the focused entry on a white highlight.
static void panel_draw(void) {
  if (prow_pickable(psel)) {  // keep the focused entry on screen
    if (psel < pscroll) pscroll = psel;
    for (;;) {
      float y = PANEL_TOP;
      for (int i = pscroll; i <= psel; i++) y += prow_h(&prows[i]);
      if (y <= PANEL_BOTTOM || pscroll >= psel) break;
      pscroll++;
    }
    while (pscroll > 0 && prows[pscroll - 1].kind == ROW_HEAD && pscroll - 1 <= psel) { pscroll--; break; }  // keep the heading
  }
  float y = PANEL_TOP;
  int slot = 0, hl = 0;
  for (int i = pscroll; i < nprows && slot < PANEL_SLOTS; i++) {
    const prow *r = &prows[i];
    float h = prow_h(r);
    if (y + h > PANEL_BOTTOM + 2) break;
    void *l = pn_label[slot], *v = pn_value[slot];
    if (l) {
      set_text(l, r->label);
      set_pos(l, SX(8 + (PANEL_W - 40) / 2), SY(y + h / 2));
      int focused = i == psel && qm_kind != MENU_INFO && qm_kind != MENU_ACTIVITY;
      if (r->kind == ROW_HEAD) set_color(l, 0.55f, 0.58f, 0.66f, 1);
      else if (focused) set_color(l, 0.06f, 0.07f, 0.10f, 1);
      else if (r->kind == ROW_LINE) set_color(l, 0.85f, 0.86f, 0.9f, 1);
      else set_color(l, 1, 1, 1, 1);
      paf_widget_set_show_alpha(l, 1.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
      if (focused) { rr_place(&pn_hl, SX(PANEL_W / 2), SY(y + h / 2), PANEL_W - 24, h - 6, 12); hl = 1; }
    }
    if (v) {
      set_text(v, r->value);
      set_pos(v, SX(PANEL_W - 120 + 50), SY(y + h / 2));
      if (i == psel && qm_kind != MENU_INFO && qm_kind != MENU_ACTIVITY) set_color(v, 0.25f, 0.27f, 0.32f, 1); else set_color(v, 0.7f, 0.72f, 0.78f, 1);
      paf_widget_set_show_alpha(v, r->value[0] ? 1.0f : 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
    }
    slot++;
    y += h;
  }
  for (; slot < PANEL_SLOTS; slot++) {
    if (pn_label[slot]) paf_widget_set_show_alpha(pn_label[slot], 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
    if (pn_value[slot]) paf_widget_set_show_alpha(pn_value[slot], 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  }
  rr_alpha(&pn_hl, hl);
}

static void qm_show(int on) {
  if (on != qm_open) se(on ? SE_OPEN : SE_CLOSE);
  qm_open = on;
  void *all[3] = { pn_dim, pn_bg, pn_heading };
  for (int i = 0; i < 3; i++) if (all[i]) paf_widget_set_show_alpha(all[i], on ? 1.0f : 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  if (on) panel_draw();
  else {
    rr_alpha(&pn_hl, 0);
    for (int i = 0; i < PANEL_SLOTS; i++) {
      if (pn_label[i]) paf_widget_set_show_alpha(pn_label[i], 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
      if (pn_value[i]) paf_widget_set_show_alpha(pn_value[i], 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
    }
  }
}

static void qm_build(void *plugin, void *scene) {
  pn_dim = make_plane(plugin, scene, MKD_ID(0x2F));
  if (pn_dim) { set_size(pn_dim, 960, 544); set_pos(pn_dim, 0, 0); set_color(pn_dim, 0, 0, 0, PANEL_DIM); }
  pn_bg = make_plane(plugin, scene, MKD_ID(0x30));
  if (pn_bg) { set_size(pn_bg, PANEL_W, 544); set_pos(pn_bg, SX(PANEL_W / 2), 0); set_color(pn_bg, 0.07f, 0.08f, 0.11f, 0.86f); }
  rr_make(&pn_hl, plugin, scene, 4, 1, 1, 1, 1);
  pn_heading = make_text(plugin, scene, MKD_ID(0x33), TEXT_TITLE, 24, 20, PANEL_W - 40, 44);
  for (int i = 0; i < PANEL_SLOTS; i++) {
    pn_label[i] = make_text(plugin, scene, MKD_ID(0x34 + i), TEXT_SMALL, 8, 0, PANEL_W - 40, 30);  // 20 px margin of its own
    pn_value[i] = make_text(plugin, scene, MKD_ID(0x44 + i), TEXT_SMALL, PANEL_W - 120, 0, 100, 30);
  }
  qm_show(0);
}

// The PSN activity feed (ur0:user/00/shell/db/act.db): "has earned a trophy in ..." etc., newest first.
#define ACT_MAX 10
static char act_text[ACT_MAX][72];
static int64_t act_rowid[ACT_MAX];
static int act_n;
static void act_row(int64_t rowid, db_col *c, int n, void *ud) {
  if (n < 21 || c[10].type != 2) return;
  int slot = act_n < ACT_MAX ? act_n++ : -1;
  if (slot < 0) {  // keep the newest ACT_MAX
    int old = 0;
    for (int i = 1; i < ACT_MAX; i++) if (act_rowid[i] < act_rowid[old]) old = i;
    if (rowid < act_rowid[old]) return;
    slot = old;
  }
  act_rowid[slot] = rowid;
  char game[40], msg[72];
  copy_col(game, sizeof(game), &c[20]);
  copy_col(msg, sizeof(msg), &c[10]);
  for (char *p = msg; *p; p++) if (*p == '\n') *p = ' ';
  sceClibSnprintf(act_text[slot], sizeof(act_text[slot]), "%s: %s", game[0] && sceClibStrcmp(game, "None") ? game : "PSN", msg);
}
static void load_activity(void) {
  act_n = 0;
  if (db_open(&db, "ur0:user/00/shell/db/act.db") < 0) return;
  int r = db_table_root(&db, "tbl_statusMainTable");
  if (r) db_walk(&db, r, 0, act_row, 0);
  db_close(&db);
  for (int i = 1; i < act_n; i++)  // newest first
    for (int j = i; j > 0 && act_rowid[j - 1] < act_rowid[j]; j--) {
      int64_t t = act_rowid[j]; act_rowid[j] = act_rowid[j - 1]; act_rowid[j - 1] = t;
      char s[72]; sceClibMemcpy(s, act_text[j], 72); sceClibMemcpy(act_text[j], act_text[j - 1], 72); sceClibMemcpy(act_text[j - 1], s, 72);
    }
}

// Fills the panel for one kind of menu and opens it.
static void qm_open_kind(int kind) {
  const app_t *a = tab_len ? &apps[tab_list[selected]] : 0;
  qm_kind = kind;
  nprows = 0; pscroll = 0;
  char s[96];
  if (kind == MENU_QUICK) {
    if (pn_heading) set_text(pn_heading, "Quick Menu");
    prow_add(ROW_HEAD, 0, "Notifications", 0);
    prow_add(ROW_ITEM, ACT_ACTIVITY, "Activity", 0);
    prow_add(ROW_HEAD, 0, "Music", 0);
    prow_add(ROW_ITEM, ACT_MUSIC, "Home Screen Music", 0);
    prow_add(ROW_ITEM, ACT_MUSIC_VOL, "Music Volume", 0);
    prow_add(ROW_HEAD, 0, "Sound and Screen", 0);
    prow_add(ROW_ITEM, ACT_SYS_VOL, "Volume", 0);
    prow_add(ROW_ITEM, ACT_BRIGHT, "Brightness", 0);
    prow_add(ROW_ITEM, ACT_SOUNDS, "Menu Sounds", 0);
    prow_add(ROW_HEAD, 0, "Application", 0);
    prow_add(ROW_ITEM, ACT_CLOSE, "Close Application", 0);
    prow_add(ROW_HEAD, 0, "System", 0);
    prow_add(ROW_ITEM, ACT_SETTINGS, "Settings", 0);
    prow_add(ROW_ITEM, ACT_REST, "Enter Rest Mode", 0);
    prow_add(ROW_ITEM, ACT_OFF, "Turn Off PS Vita", 0);
    prow_add(ROW_ITEM, ACT_RESTART, "Restart PS Vita", 0);
  } else if (kind == MENU_OPTIONS && a) {
    if (pn_heading) set_text(pn_heading, a->title);
    prow_add(ROW_ITEM, ACT_PLAY, is_running(a) ? "Resume" : a->tab == TAB_GAMES ? "Play" : "Open", 0);
    prow_add(ROW_ITEM, ACT_INFO, "Information", 0);
    prow_add(ROW_ITEM, ACT_CLOSE, "Close Application", 0);
  } else if (kind == MENU_INFO && a) {
    if (pn_heading) set_text(pn_heading, a->title);
    prow_add(ROW_HEAD, 0, "Title ID", 0);
    sceClibSnprintf(s, sizeof(s), "%s (%s)", a->id, a->tab == TAB_GAMES ? "Games" : "Media");
    prow_add(ROW_LINE, 0, s, 0);
    prow_add(ROW_HEAD, 0, "Trophies", 0);
    if (a->trophy_progress >= 0) sceClibSnprintf(s, sizeof(s), "%d%%: %d of %d earned", a->trophy_progress, a->trophy_got, a->trophy_total);
    else sceClibSnprintf(s, sizeof(s), "No trophies");
    prow_add(ROW_LINE, 0, s, 0);
    prow_add(ROW_HEAD, 0, "Activity", 0);
    played_text(a, s, sizeof(s));
    prow_add(ROW_LINE, 0, s, 0);
  } else if (kind == MENU_ACTIVITY) {
    if (pn_heading) set_text(pn_heading, "Activity");
    load_activity();
    if (!act_n) prow_add(ROW_LINE, 0, "Nothing yet", 0);
    for (int i = 0; i < act_n; i++) prow_add(ROW_LINE, 0, act_text[i], 0);
  }
  psel = 0;
  while (psel < nprows && !prow_pickable(psel)) psel++;
  if (psel >= nprows) psel = 0;
  prow_values();
  qm_show(1);
  if (qm_open) panel_draw();
}

static void slider(int action, int delta) {
  if (action == ACT_MUSIC_VOL) { set_music_vol += delta * 5; if (set_music_vol < 0) set_music_vol = 0; if (set_music_vol > 100) set_music_vol = 100; save_settings(); }
  else if (action == ACT_SYS_VOL) {
    int v = 0;
    sceAVConfigGetSystemVol(&v);
    v += delta; if (v < 0) v = 0; if (v > 30) v = 30;
    sceAVConfigSetSystemVol(v);
  } else if (action == ACT_BRIGHT) {
    int max = 0;
    set_bright += delta * 10; if (set_bright < 10) set_bright = 10; if (set_bright > 100) set_bright = 100;
    if (sceAVConfigGetDisplayMaxBrightness(&max) >= 0 && max > 0) sceAVConfigSetDisplayBrightness(max * set_bright / 100);
    save_settings();
  } else return;
  se(SE_MOVE);
  prow_values();
  panel_draw();
}

static void launch_selected(void);
static void qm_choose(void) {
  if (qm_kind == MENU_INFO || qm_kind == MENU_ACTIVITY) {  // back to where they came from
    qm_open_kind(qm_kind == MENU_INFO ? MENU_OPTIONS : MENU_QUICK);
    return;
  }
  if (!prow_pickable(psel)) return;
  int r = 0, action = prows[psel].action;
  switch (action) {
  case ACT_ACTIVITY: qm_open_kind(MENU_ACTIVITY); return;
  case ACT_INFO: qm_open_kind(MENU_INFO); return;
  case ACT_MUSIC: set_music = !set_music; save_settings(); se(SE_MOVE); prow_values(); panel_draw(); return;
  case ACT_SOUNDS: set_sounds = !set_sounds; save_settings(); se(SE_MOVE); prow_values(); panel_draw(); return;
  case ACT_MUSIC_VOL: case ACT_SYS_VOL: case ACT_BRIGHT: slider(action, 1); return;
  }
  qm_show(0);
  switch (action) {
  case ACT_PLAY: launch_selected(); return;
  case ACT_CLOSE: r = sceAppMgrDestroyOtherApp(); break;
  case ACT_SETTINGS: r = open_settings(); break;
  case ACT_REST: r = scePowerRequestSuspend(); break;
  case ACT_OFF: r = scePowerRequestStandby(); break;
  case ACT_RESTART: r = scePowerRequestColdReset(); break;
  }
  log_line("panel: action %d -> 0x%08X\n", action, r);
}

// The panel's controls while it's open: up / down (skipping headings), left / right for sliders,
// Cross to choose, Circle / PS / Triangle to close (Circle goes back from a sub-list).
static void panel_input(uint32_t pressed, uint32_t dir, int step) {
  if (step && (dir & SCE_CTRL_UP)) {
    int i = psel - 1;
    while (i >= 0 && !prow_pickable(i)) i--;
    if (i >= 0) { psel = i; se(SE_MOVE); }
    else if (pscroll > 0) pscroll--;  // read-only lists: just scroll
    panel_draw();
  }
  if (step && (dir & SCE_CTRL_DOWN)) {
    int i = psel + 1;
    while (i < nprows && !prow_pickable(i)) i++;
    if (i < nprows) { psel = i; se(SE_MOVE); }
    else if (pscroll < nprows - 1) pscroll++;
    panel_draw();
  }
  if (step && (dir & SCE_CTRL_LEFT) && prow_pickable(psel)) slider(prows[psel].action, -1);
  if (step && (dir & SCE_CTRL_RIGHT) && prow_pickable(psel)) slider(prows[psel].action, 1);
  if (pressed & SCE_CTRL_CROSS) qm_choose();
  else if (pressed & SCE_CTRL_CIRCLE) {
    if (qm_kind == MENU_INFO) qm_open_kind(MENU_OPTIONS);
    else if (qm_kind == MENU_ACTIVITY) qm_open_kind(MENU_QUICK);
    else qm_show(0);
  } else if (pressed & (SCE_CTRL_PSBUTTON | SCE_CTRL_TRIANGLE)) qm_show(0);
}

// ---------- background art ----------
// The selected app's pic0.png (960x544) or LiveArea background, loaded once the selection has
// rested a moment. They're ~1 MB decoded, far more than the shared default pool takes, and pools
// of our own crashed (video memory) or starved (system memory) the shell. So we borrow LiveArea's
// 1 MB pool (SceShellLiveareaSurfacePool): LiveArea is hidden, and we only use it while no app is
// running (a running app's LiveArea could load into it), one picture at a time.
#define ART_SETTLE 20   // frames the selection must rest before its art loads
static void *art_pool;
static int art_pool_failed, art_for = -1, settle;
static uint8_t art_buf[448 * 1024];

static void *livearea_pool;  // captured when the shell makes it (see the SurfacePool hook)

static int make_art_pool(void) {
  if (art_pool) return 1;
  if (!livearea_pool) {
    if (!art_pool_failed) log_line("art: LiveArea's pool wasn't seen, no background art\n");
    art_pool_failed = 1;
    return 0;
  }
  art_pool = livearea_pool;
  return 1;
}

static int apps_running(void) { return running_n; }

static void update_running(void) {
  SceInt32 ids[4];
  int n = sceAppMgrGetRunningAppIdListForShell(ids, 4), changed = 0;
  if (n < 0) n = 0;
  char now[4][16];
  // only apps on the home screen count (system background processes like NPXS10079 don't)
  int k = 0;
  for (int i = 0; i < n; i++) {
    char id[16];
    sceClibMemset(id, 0, 16);
    SceUID pid = sceAppMgrGetProcessIdByAppIdForShell(ids[i]);
    if (pid < 0 || sceAppMgrAppParamGetString(pid, 12, id, 16) < 0) continue;  // 12: title id
    for (int j = 0; j < app_count; j++)
      if (!sceClibStrcmp(apps[j].id, id)) { sceClibMemcpy(now[k++], id, 16); break; }
  }
  n = k;
  if (n != running_n) changed = 1;
  for (int i = 0; i < n && !changed; i++) if (sceClibStrcmp(now[i], running_id[i])) changed = 1;
  if (!changed) return;
  for (int i = 0; i < n; i++) sceClibMemcpy(running_id[i], now[i], 16);
  running_n = n;
  log_line("running: %d (%s)\n", n, n ? running_id[0] : "-");
  show_selection();
}

static void show_art(int on) {
  art_shown = on;
  if (art) paf_widget_set_show_alpha(art, on ? 1.0f : 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  if (art_dim) paf_widget_set_show_alpha(art_dim, on ? 1.0f : 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
}

static void load_art(int i) {
  art_for = i;
  if (!art || !make_art_pool()) return;
  set_texture(art, 0);  // free the old picture first
  show_art(0);
  static const char *const paths[] = { ASSET_DIR "/art/%s.png", "ur0:appmeta/%s/pic0.png", "ur0:appmeta/%s/livearea/contents/bg0.png",
                                       "ur0:appmeta/%s/livearea/contents/bg.png", "vs0:app/%s/sce_sys/pic0.png" };
  for (unsigned p = 0; p < sizeof(paths) / sizeof(paths[0]); p++) {
    char path[96];
    sceClibSnprintf(path, sizeof(path), paths[p], apps[i].id);
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) continue;
    int n = sceIoRead(fd, art_buf, sizeof(art_buf));
    sceIoClose(fd);
    if (n <= 0 || n >= (int)sizeof(art_buf)) { log_line("art %s: too big\n", path); continue; }
    void *saved = icon_pool;  // load_surface uses icon_pool: point it at the art pool for this one
    icon_pool = art_pool;
    int err = 0;
    void *surface = load_surface(art_buf, n, &err);
    icon_pool = saved;
    if (!surface) { log_line("art %s: 0x%08X\n", path, err); continue; }
    set_texture(art, surface);
    paf_surface_release(surface);
    set_color(art, 1, 1, 1, 1);
    show_art(1);
    return;
  }
}

#define ART_ENABLED 1
static void drop_art(void) {
  if (art) set_texture(art, 0);
  show_art(0);
  art_for = -1;
}

static void update_art(void) {
  if (!ART_ENABLED || frames < ICON_START_FRAME + 30 || !tab_len) return;
  if (frames % 30 == 0 && apps_running()) {  // a running app's LiveArea may need the pool
    if (art_shown) { drop_art(); log_line("art: dropped, an app is running\n"); }
    return;
  }
  if (frames % 30 != 0 && art_for < 0 && apps_running()) return;
  int i = tab_list[selected];
  if (i == art_for) { settle = 0; return; }
  if (++settle >= ART_SETTLE) { settle = 0; load_art(i); }
}

// ---------- lock screen (PS5 "Press the PS button") ----------
// The Vita's lock screen is power_manage_plugin's pages 0x2D42C31C (wallpaper) and 0xA3C0A317
// (clock, notifications, the peel corner). We hide both and draw the PS5 start screen on the
// wallpaper page; the PS button unlocks by calling the handler the peel gesture ends in
// (SceShell 3.65 FUN_8123dab4: lock->vtable[3](lock, 0) and the unlock sound). That address is
// only used if the code there is byte-for-byte what we analysed; otherwise the stock lock stays.
#define LOCK_PAGE_BG 0x2D42C31C
#define LOCK_PAGE_GROUP 0xA3C0A317
#define LOCK_BG_PLANE 0xD487E9DD
#define LOCK_PLANE_STYLE 0x5337D99C   // power_manage_plugin.rco: plain plane
#define LOCK_TEXT_STYLE 0x90321C31    //   32 px text with shadow
#define TEXT_CENTER 0xDA7DB816        // topmenu_plugin.rco: 26 px, centred
#define UNLOCK_OFFSET 0x23DAB4
static const uint8_t unlock_code[24] = { 0x10, 0xb5, 0x4c, 0xf2, 0x08, 0x00, 0xc8, 0xf2, 0x5a, 0x10, 0x00, 0x68,
                                         0x00, 0x21, 0x02, 0x68, 0xd2, 0x68, 0x90, 0x47, 0x1f, 0xf2, 0xee, 0xe9 };
static void (*unlock_fn)(void);
static int unlock_checked, lock_open, lock_frames;

// Where SceShell's code is: it's a relocatable executable (ELF type 0xFE04), so the loader may
// place it anywhere and patch its absolute (movw/movt) addresses. TopMenu's constructor opens the
// home pages from two known call sites (link-time return addresses 0x8127436C for page
// 0x5E9535B3 and 0x812749FC for page 0x9F7C030D), so the PageOpen hook's return addresses give
// the load base twice; both must agree.
#define LINK_BASE 0x81000000u
#define RA_HOME_PAGE (0x8127436Cu - LINK_BASE)
#define RA_HOME_PAGE2 (0x812749FCu - LINK_BASE)
static uintptr_t shell_base, shell_base2;

static int find_unlock(void) {
  if (unlock_checked) return unlock_fn != 0;
  if (!shell_base || !shell_base2) return 0;  // not seen yet
  unlock_checked = 1;
  if (shell_base != shell_base2) {
    log_line("lock: home pages give different bases (%p, %p), keeping the stock lock screen\n", (void *)shell_base, (void *)shell_base2);
    return 0;
  }
  uint8_t *code = (uint8_t *)(shell_base + UNLOCK_OFFSET);
  // compare all but bytes 2..9 (movw/movt of the lock object's address, which the loader patches)
  int same = !sceClibMemcmp(code, unlock_code, 2) && !sceClibMemcmp(code + 10, unlock_code + 10, sizeof(unlock_code) - 10);
  if (!same) {
    char got[64], want[64];
    for (int i = 0; i < 24; i++) { sceClibSnprintf(got + i * 2, 3, "%02x", code[i]); sceClibSnprintf(want + i * 2, 3, "%02x", unlock_code[i]); }
    log_line("lock: unlock code differs (base %p), keeping the stock lock screen\n  got:      %s\n  expected: %s\n", (void *)shell_base, got, want);
    return 0;
  }
  unlock_fn = (void (*)(void))((uintptr_t)code | 1);  // Thumb
  log_line("lock: unlock handler at %p\n", unlock_fn);
  return 1;
}

static void *lock_circle(void *plugin, void *scene, uint32_t id, float x, float y, float d, float r, float g, float b, float a) {
  void *c = make_widget(plugin, scene, "plane", id, LOCK_PLANE_STYLE);
  if (!c) return 0;
  if (circle_surface) set_texture(c, circle_surface);
  set_size(c, d, d);
  set_pos(c, SX(x), SY(y));
  set_color(c, r, g, b, a);
  return c;
}

// Builds the start screen on the lock wallpaper page: plain dark background, the line of text,
// and the PS button logo from the firmware's own home screen resources (topmenu texture
// 0xA1ECDCEE) with a thin light ring around it.
#define PS_LOGO_TEXTURE 0xA1ECDCEE
static void build_lock(void *plugin, void *scene) {
  paf_idparam p = idparam(LOCK_BG_PLANE);
  void *wall = paf_widget_find_child(scene, &p, 0);
  if (wall) paf_widget_set_show_alpha(wall, 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  if (!circle_surface) { int e = 0; circle_surface = load_surface(circle_png, sizeof(circle_png), &e); }
  void *bg = make_widget(plugin, scene, "plane", MKD_ID(0x600), LOCK_PLANE_STYLE);
  if (bg) { set_size(bg, 960, 544); set_pos(bg, 0, 0); set_color(bg, 0.06f, 0.06f, 0.08f, 1.0f); }
  lock_circle(plugin, scene, MKD_ID(0x630), 480, 282, 100, 0.72f, 0.72f, 0.75f, 0.9f);  // ring
  lock_circle(plugin, scene, MKD_ID(0x631), 480, 282, 92, 0.06f, 0.06f, 0.08f, 1.0f);
  void *logo = make_widget(plugin, scene, "plane", MKD_ID(0x632), LOCK_PLANE_STYLE);
  if (logo && home_plugin) {
    void *tex = 0;
    paf_idparam t = idparam(PS_LOGO_TEXTURE);
    paf_plugin_get_texture(&tex, home_plugin, &t);
    if (tex) { set_texture(logo, tex); paf_surface_release(tex); }
    else log_line("lock: PS logo texture not found\n");
    set_size(logo, 88, 88);
    set_pos(logo, SX(480), SY(282));
    set_color(logo, 1, 1, 1, 1);
  }
  void *text;
  if (home_plugin) text = make_widget(home_plugin, scene, "text", MKD_ID(0x640), TEXT_CENTER);
  else text = make_widget(plugin, scene, "text", MKD_ID(0x640), LOCK_TEXT_STYLE);
  if (text) { set_size(text, 960, 60); set_pos(text, 0, SY(128)); set_text(text, "Press the PS button on your controller."); set_color(text, 0.92f, 0.92f, 0.94f, 1.0f); }
  log_line("lock: start screen built\n");
}

// ---------- refresh ----------
// New, removed or rearranged apps (app.db) and new trophies (trophy db) show up without a reboot:
// both files are checked every two seconds and reread when their modification time changes.
#define TROPHY_DB "ur0:user/00/trophy/db/trophy_local.db"
static int icons_loaded;  // (also counted by update_icons below)
static SceDateTime app_db_time, trophy_db_time;
static int spare_tiles;  // tiles made beyond the current apps, so new apps keep the drawing order

static int file_changed(const char *path, SceDateTime *last) {
  SceIoStat st;
  if (sceIoGetstat(path, &st) < 0) return 0;
  int changed = sceClibMemcmp(&st.st_mtime, last, sizeof(*last)) != 0;
  *last = st.st_mtime;
  return changed;
}

static void reload_apps(void) {
  char keep[16];
  sceClibStrncpy(keep, tab_len ? apps[tab_list[selected]].id : "", 15);
  for (int i = 0; i < app_count; i++) {
    if (icon_state[i] == 1 && tiles[i]) set_texture(tiles[i], 0);
    icon_state[i] = 0;
    icon_rounded[i] = 0;
  }
  icons_loaded = 0;
  drop_art();
  app_count = 0;
  page_count = 0;
  library_mode = 0;
  library_index = -1;
  load_apps();
  for (int i = 0; i < MAX_APPS; i++) {
    if (!tiles[i]) continue;
    placed[i] = 0;
    if (i >= app_count) { set_pos(tiles[i], -2000.0f, 0); continue; }
    set_color(tiles[i], PLACEHOLDER);
  }
  if (app_count > spare_tiles) log_line("refresh: %d apps but only %d tiles\n", app_count, spare_tiles);
  if (app_count > spare_tiles) app_count = spare_tiles;
  fill_tab();
  selected = 0;
  for (int k = 0; k < tab_len; k++) if (!sceClibStrcmp(apps[tab_list[k]].id, keep)) selected = k;
  char order[160];
  int n = 0;
  for (int k = 0; k < tab_len && k < 14 && n < (int)sizeof(order) - 12; k++) n += sceClibSnprintf(order + n, sizeof(order) - n, "%s ", apps[tab_list[k]].id);
  log_line("refresh: row %s(selected %d of %d, library %d)\n", order, selected, tab_len, library_index);
  first_visible = selected > FIRST_SLOTS ? selected - FIRST_SLOTS : 0;
  retarget();
  for (int i = 0; i < app_count; i++) cur[i] = target[i];
  frame_cur = frame_target;
  log_line("refresh: %d apps\n", app_count);
}

static void check_refresh(void) {
  int apps_changed = file_changed("ur0:shell/db/app.db", &app_db_time);
  int trophies_changed = file_changed(TROPHY_DB, &trophy_db_time);
  if (apps_changed || trophies_changed) reload_apps();
}

// ---------- music ----------
// PS5-like home screen music: ux0:data/mkd-ps5shell/music.pcm (raw 16-bit stereo 48 kHz,
// looped), quiet, only while the home screen is in front and no app runs. A thread feeds the
// audio port and fades in and out; it stops by itself if the home screen stops ticking.
static volatile int stopping;
#define MUSIC_FILE ASSET_DIR "/music.pcm"
#define MUSIC_GRAIN 1024
static volatile int music_want;
static volatile SceInt64 music_heartbeat;

static int music_thread(SceSize args, void *argp) {
  static int16_t buf[MUSIC_GRAIN * 2];
  SceUID fd = sceIoOpen(MUSIC_FILE, SCE_O_RDONLY, 0);
  if (fd < 0) { log_line("music: no %s\n", MUSIC_FILE); return sceKernelExitDeleteThread(0); }
  int port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, MUSIC_GRAIN, 48000, SCE_AUDIO_OUT_MODE_STEREO);
  if (port < 0) port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, MUSIC_GRAIN, 48000, SCE_AUDIO_OUT_MODE_STEREO);
  if (port < 0) { log_line("music: no audio port (0x%08X)\n", port); sceIoClose(fd); return sceKernelExitDeleteThread(0); }
  log_line("music: playing on port %d\n", port);
  float level = 0;
  while (!stopping) {
    int alive = sceKernelGetProcessTimeWide() - music_heartbeat < 300000;  // home screen still ticking
    float want = music_want && alive && set_music ? set_music_vol / 100.0f : 0;
    level += (want - level) * 0.05f;  // ~0.5 s fades
    if (level < 0.002f && want == 0) { level = 0; sceKernelDelayThread(50000); continue; }
    int n = sceIoRead(fd, buf, sizeof(buf));
    if (n < (int)sizeof(buf)) {  // loop
      sceIoLseek(fd, 0, SCE_SEEK_SET);
      if (n <= 0) continue;
      sceClibMemset((uint8_t *)buf + n, 0, sizeof(buf) - n);
    }
    int vol[2] = { (int)(level * SCE_AUDIO_VOLUME_0DB), (int)(level * SCE_AUDIO_VOLUME_0DB) };
    sceAudioOutSetVolume(port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
    sceAudioOutOutput(port, buf);
  }
  sceAudioOutReleasePort(port);
  sceIoClose(fd);
  return sceKernelExitDeleteThread(0);
}

// ---------- per frame ----------
// Icons stay loaded only for tiles near the visible part of the row: one icon is dropped or loaded
// per frame, dropping first. The default pool held 14 icons (and fails cleanly past that).
static int icons_loaded;

// The icons worth having loaded: the tiles on screen (9 in the row; in the grid the 9 around the
// selection), nearest to the selection first.
#define ICONS_ON_SCREEN 9
#define POOL_FULL 0x80AF2200
static int icon_cap = ICONS_ON_SCREEN;   // lowered when the shared pool says it's full
static int icon_retry[MAX_APPS];          // frame before which a "pool full" icon isn't retried

static void icon_window(int *k0, int *k1) {
  if (library_mode) { *k0 = selected - ICONS_ON_SCREEN / 2; if (*k0 < first_visible) *k0 = first_visible; }
  else *k0 = first_visible;
  *k1 = *k0 + ICONS_ON_SCREEN - 1;
  if (*k0 < 0) *k0 = 0;
  if (*k1 >= tab_len) *k1 = tab_len - 1;
}

static int wanted(int i) {
  if (apps[i].tab != tab) return 0;
  int k0, k1;
  icon_window(&k0, &k1);
  for (int k = k0; k <= k1; k++) if (tab_list[k] == i) return 1;
  return 0;
}

static void update_icons(void) {
  if (frames < ICON_START_FRAME) return;
  for (int i = 0; i < app_count; i++) {  // drop what scrolled away first
    if (icon_state[i] == 1 && !wanted(i)) {
      set_texture(tiles[i], 0);
      set_color(tiles[i], PLACEHOLDER);
      icon_state[i] = 0;
      icons_loaded--;
      return;
    }
  }
  if (icons_loaded >= icon_cap) return;
  int k0, k1;
  icon_window(&k0, &k1);
  for (int d = 0; d <= k1 - k0; d++) {  // outward from the selection
    for (int side = 0; side < 2; side++) {
      int k = side ? selected - d : selected + d;
      if (k < k0 || k > k1 || (side && d == 0)) continue;
      int i = tab_list[k];
      if (icon_state[i] != 0 || !tiles[i] || frames < icon_retry[i]) continue;
      int rounded = 0;
      int r = load_icon(tiles[i], &apps[i], &rounded);
      icon_rounded[i] = rounded;
      if (r == 0) {
        icon_state[i] = 1;
        icons_loaded++;
        set_color(tiles[i], 1.0f, 1.0f, 1.0f, 1.0f);  // untinted icon
        if (!rounded) log_line("icon %s: not rounded (format or palette full)\n", apps[i].id);
      } else if ((uint32_t)r == POOL_FULL) {
        // the shared pool is full: keep below this many from now on, try this one again later
        icon_cap = icons_loaded > 3 ? icons_loaded : 3;
        icon_retry[i] = frames + 90;
        log_line("icon %s: pool full at %d icons, keeping to %d\n", apps[i].id, icons_loaded, icon_cap);
      } else {
        icon_state[i] = 2;  // no icon file
        log_line("icon %s: 0x%08X\n", apps[i].id, r);
      }
      return;
    }
  }
}

static void load_masks(void) {
  for (int c = 0; c < 4; c++) {
    int err = 0;
    mask_surface[c] = load_surface(mask_png[c], mask_png_size[c], &err);
    if (!mask_surface[c]) log_line("mask %d: 0x%08X\n", c, err);
  }
  for (int slot = 0; slot < MASK_ALL; slot++)
    for (int c = 0; c < 4; c++)
      if (masks[slot][c] && mask_surface[c]) set_texture(masks[slot][c], mask_surface[c]);
  masks_ready = mask_surface[0] && mask_surface[1] && mask_surface[2] && mask_surface[3];
  log_line("masks: %s\n", masks_ready ? "ready" : "failed, square corners");
  for (int c = 0; c < 4; c++) {
    int e = 0;
    ring_surface[c] = load_surface(ring_png[c], ring_png_size[c], &e);
    if (ring_surface[c] && frame_corner[c]) {
      set_texture(frame_corner[c], ring_surface[c]);
      paf_widget_set_show_alpha(frame_corner[c], 1.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
    }
  }
  int err = 0;
  if (!circle_surface) circle_surface = load_surface(circle_png, sizeof(circle_png), &err);
  for (int c = 0; c < 4; c++) qdisc_surface[c] = load_surface(qdisc_png[c], qdisc_png_size[c], &err);
  log_line("discs: %s\n", qdisc_surface[0] && qdisc_surface[3] ? "ready" : "failed");
  if (avatar_widget) {  // the avatar picture (round), or a plain person
    void *av = 0;
    SceUID af = sceIoOpen(ASSET_DIR "/avatar.png", SCE_O_RDONLY, 0);
    if (af >= 0) {
      int n = sceIoRead(af, icon_buf, sizeof(icon_buf));
      sceIoClose(af);
      if (n > 0 && n < (int)sizeof(icon_buf)) av = load_surface(icon_buf, n, &err);
      if (av) round_texture_r(av, 0.5f);
    }
    if (!av) av = load_surface(person_png, sizeof(person_png), &err);
    if (av) { set_texture(avatar_widget, av); set_color(avatar_widget, 1, 1, 1, 1); paf_widget_set_show_alpha(avatar_widget, 1.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0); }
  }
  void *gear = load_surface(gear_png, sizeof(gear_png), &err);
  if (gear && gear_widget) {
    set_texture(gear_widget, gear);
    set_color(gear_widget, 0.85f, 0.86f, 0.9f, 1.0f);
    paf_widget_set_show_alpha(gear_widget, 1.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  }
  style_buttons();
  for (int i = 0; i < rrect_count; i++) {
    for (int c = 0; c < 4; c++) if (rrects[i]->c[c] && qdisc_surface[c]) set_texture(rrects[i]->c[c], qdisc_surface[c]);
    rr_alpha(rrects[i], rrects[i]->shown);
  }
}

static uint32_t last_buttons;
static int hold_frames, touch_down, touch_x, touch_y, touch_moved;

// Frames since the home screen came (back) to the front, judged from gaps between frames and from
// LiveArea/quick-menu pages; logged so the rule can be tightened.
static int steady;
static SceInt64 last_frame_time;

static void power_dialog_frame(void);
static void on_frame(void *ud) {
  if (built != 1) return;
  frames++;
  SceInt64 now = sceKernelGetProcessTimeWide();
  if (last_frame_time && now - last_frame_time > 100000) { log_line("frame gap %lld ms\n", (now - last_frame_time) / 1000); steady = 0; }
  last_frame_time = now;
  steady++;
  if (frames == ICON_START_FRAME) load_masks();
  update_icons();
  animate();
  update_art();
  power_dialog_frame();
  if (frames % 30 == 1) update_clock();
  if (frames % 30 == 15) { update_running(); hide_status_bar(); }
  if (frames % 120 == 60 && frames > ICON_START_FRAME && !qm_open) check_refresh();
  music_heartbeat = sceKernelGetProcessTimeWide();
  music_want = livearea_pages == 0 && impose_pages == 0 && !lock_open && running_n == 0;
  // The home screen has run ~20 s without crashing the shell: this boot is good.
  if (frames == 1200) { guard_clear(); log_line("home: stable, %d icons loaded\n", icons_loaded); }

  int in_front = livearea_pages == 0 && impose_pages == 0;
  if (!in_front) steady = 0;
  SceCtrlData pad;
  sceClibMemset(&pad, 0, sizeof(pad));
  if (!in_front || sceCtrlPeekBufferPositive(0, &pad, 1) < 0) { pad.buttons = 0; pad.lx = pad.ly = 128; }
  uint32_t seen = pad.buttons;  // the shell does get SCE_CTRL_PSBUTTON
  uint32_t pressed = seen & ~last_buttons;
  last_buttons = seen;
  if (app_in_front) {
    // back home: the PS button (also the one that brought us back), or the app closed
    // (the running list lags behind a launch: give the app 2 s to show up in it)
    app_front_frames++;
    if ((pressed & SCE_CTRL_PSBUTTON) || (running_n == 0 && app_front_frames > 120)) {
      // closed without the PS button (e.g. from the quick menu): the next PS press is for us again
      if (!(pressed & SCE_CTRL_PSBUTTON)) ignore_next_ps = 0;
      app_in_front = 0;
      log_line("home: back in front\n");
    }
    touch_down = 0;
    return;
  }
  if (lock_open) {  // on the start screen only the PS button does anything: it unlocks
    lock_frames++;
    // The PS button doesn't show up in sceCtrlPeekBufferPositive while locked (only the power
    // button did): also read the other buttons APIs, and accept Cross.
    SceCtrlData lp, lp2, lpe;
    static uint32_t lock_last;
    sceClibMemset(&lp, 0, sizeof(lp)); sceClibMemset(&lp2, 0, sizeof(lp2)); sceClibMemset(&lpe, 0, sizeof(lpe));
    sceCtrlPeekBufferPositive(0, &lp, 1);
    sceCtrlPeekBufferPositive2(0, &lp2, 1);
    sceCtrlPeekBufferPositiveExt2(0, &lpe, 1);
    uint32_t all = lp.buttons | lp2.buttons | lpe.buttons;
    uint32_t lpressed = all & ~lock_last;
    lock_last = all;
    if (lpressed) log_line("lock: buttons 0x%08X positive2 0x%08X ext2 0x%08X\n", lp.buttons, lp2.buttons, lpe.buttons);
    // a tap also unlocks: a safety net in case the PS button doesn't reach the shell when locked
    SceTouchData lt;
    static int lock_touch;
    sceClibMemset(&lt, 0, sizeof(lt));
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &lt, 1) < 0) lt.reportNum = 0;
    int tapped = lock_touch && lt.reportNum == 0;
    lock_touch = lt.reportNum > 0;
    if (((lpressed & (SCE_CTRL_PSBUTTON | SCE_CTRL_CROSS)) || tapped) && lock_frames > 15 && unlock_fn) {
      log_line("lock: %s, unlocking\n", tapped ? "tap" : (lpressed & SCE_CTRL_PSBUTTON) ? "PS button" : "Cross");
      lock_open = 0;
      unlock_fn();
    }
    return;
  }

  if ((pressed & SCE_CTRL_PSBUTTON) && !qm_open) {
    if (ignore_next_ps || steady < 30) log_line("PS ignored (steady %d, after launch %d)\n", steady, ignore_next_ps);
    else if (frames > ICON_START_FRAME) { qm_open_kind(MENU_QUICK); ignore_next_ps = 0; return; }
    ignore_next_ps = 0;
  }
  if ((pressed & SCE_CTRL_TRIANGLE) && !qm_open && frames > ICON_START_FRAME && tab_len) { qm_open_kind(MENU_OPTIONS); return; }  // the PS5 Options button
  if ((pressed & SCE_CTRL_LTRIGGER) && !qm_open) switch_tab(TAB_GAMES);
  if ((pressed & SCE_CTRL_RTRIGGER) && !qm_open) switch_tab(TAB_MEDIA);
  // the left stick works like the D-pad
  uint32_t dir = pad.buttons & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT | SCE_CTRL_UP | SCE_CTRL_DOWN);
  if (pad.lx < 50) dir |= SCE_CTRL_LEFT;
  if (pad.lx > 205) dir |= SCE_CTRL_RIGHT;
  if (pad.ly < 50) dir |= SCE_CTRL_UP;
  if (pad.ly > 205) dir |= SCE_CTRL_DOWN;
  static uint32_t last_dir;
  if (dir && dir == last_dir) hold_frames++;
  else hold_frames = 0;
  last_dir = dir;
  int step = dir && (hold_frames == 0 || (hold_frames > 18 && hold_frames % 5 == 0));
  if (qm_open) { panel_input(pressed, dir, step); return; }  // the panel has the controls while it's open
  if (library_mode) {
    if (step && (dir & SCE_CTRL_RIGHT)) move_to(selected + 1);
    if (step && (dir & SCE_CTRL_LEFT)) move_to(selected - 1);
    if (step && (dir & SCE_CTRL_DOWN)) move_to(selected + GRID_COLS < tab_len ? selected + GRID_COLS : tab_len - 1);
    if (step && (dir & SCE_CTRL_UP) && selected >= GRID_COLS) move_to(selected - GRID_COLS);
    if ((pressed & SCE_CTRL_CROSS) && frames > ICON_START_FRAME) launch_selected();
    if (pressed & SCE_CTRL_CIRCLE) set_library(0);
    return;
  }
  if (focus == FOCUS_ROW) {
    if (step && (dir & SCE_CTRL_RIGHT)) move_to(selected + 1);
    if (step && (dir & SCE_CTRL_LEFT)) move_to(selected - 1);
    if (step && (dir & SCE_CTRL_DOWN) && tab_len) { focus = FOCUS_BUTTONS; button_sel = 0; style_buttons(); se(SE_MOVE); }
    if (step && (dir & SCE_CTRL_UP)) { focus = FOCUS_TOP; top_sel = tab; style_buttons(); se(SE_MOVE); }
    if ((pressed & SCE_CTRL_CROSS) && frames > ICON_START_FRAME) launch_selected();
  } else if (focus == FOCUS_TOP) {
    if (step && (dir & SCE_CTRL_LEFT) && top_sel > 0) { top_sel--; style_buttons(); se(SE_MOVE); }
    if (step && (dir & SCE_CTRL_RIGHT) && top_sel < 3) { top_sel++; style_buttons(); se(SE_MOVE); }
    if ((step && (dir & SCE_CTRL_DOWN)) || (pressed & SCE_CTRL_CIRCLE)) { focus = FOCUS_ROW; style_buttons(); se(SE_MOVE); }
    if ((pressed & SCE_CTRL_CROSS) && frames > ICON_START_FRAME) {
      if (top_sel == 3) open_settings();
      else if (top_sel == 2) qm_open_kind(MENU_QUICK);  // the profile opens the panel
      else { switch_tab(top_sel); focus = FOCUS_ROW; style_buttons(); }
    }
  } else {
    if (step && (dir & SCE_CTRL_UP)) { focus = FOCUS_ROW; style_buttons(); se(SE_MOVE); }
    if (step && (dir & SCE_CTRL_RIGHT) && button_sel == 0) { button_sel = 1; style_buttons(); se(SE_MOVE); }
    if (step && (dir & SCE_CTRL_LEFT) && button_sel == 1) { button_sel = 0; style_buttons(); se(SE_MOVE); }
    if ((pressed & SCE_CTRL_CROSS) && frames > ICON_START_FRAME) {
      if (button_sel == 0) launch_selected();
      else qm_open_kind(MENU_OPTIONS);
    }
    if (pressed & SCE_CTRL_CIRCLE) { focus = FOCUS_ROW; style_buttons(); }
  }

  SceTouchData touch;
  sceClibMemset(&touch, 0, sizeof(touch));
  if (!in_front || sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) < 0) touch.reportNum = 0;
  if (touch.reportNum > 0) {
    int x = touch.report[0].x, y = touch.report[0].y;
    static int swipe_x;
    if (!touch_down) { touch_down = 1; touch_x = x; touch_y = y; touch_moved = 0; swipe_x = x; }
    else if ((x - touch_x) * (x - touch_x) + (y - touch_y) * (y - touch_y) > 40 * 40) touch_moved = 1;
    // swiping across the row scrolls it: one tile per ~60 px of finger travel
    if (touch_down && touch_y / 2 > 50 && touch_y / 2 < ROW_TOP + TILE_SEL + 30 && frames > ICON_START_FRAME) {
      while (x - swipe_x <= -120) { move_to(selected + 1); swipe_x -= 120; }
      while (x - swipe_x >= 120) { move_to(selected - 1); swipe_x += 120; }
    }
  } else if (touch_down) {
    touch_down = 0;
    if (!touch_moved && frames > ICON_START_FRAME) {
      if (touch_y / 2 < 50 && touch_x / 2 >= GEAR_X - 8 && touch_x / 2 <= GEAR_X + GEAR_S + 10) open_settings();
      else if (touch_y / 2 < 50 && touch_x / 2 >= AVATAR_X - 8 && touch_x / 2 < GEAR_X - 8) qm_open_kind(MENU_QUICK);
      else if (tab_at(touch_x, touch_y) >= 0) switch_tab(tab_at(touch_x, touch_y));
      else if (on_play_button(touch_x, touch_y)) launch_selected();
      else if (on_more_button(touch_x, touch_y) && tab_len) qm_open_kind(MENU_OPTIONS);
      else {
        int i = tile_at(touch_x, touch_y);
        if (i >= 0 && i == selected) launch_selected();  // tap the selected tile: start it
        else move_to(i);
        if (i >= 0 && focus != FOCUS_ROW) { focus = FOCUS_ROW; style_buttons(); }
      }
    }
  }
}

static void build_home(void *plugin, void *scene) {
  if (built || !scene) return;
  if (skip_home) { log_line("home: skipped (last boot crashed here; delete " GUARD_FILE " to retry)\n"); built = -1; return; }
  if (!find_empty_string()) return;
  guard_set();
  home_plugin = plugin;
  home_scene = scene;

  paf_idparam p = idparam(TOPMENU_SCROLL_VIEW);
  void *bubbles = paf_widget_find_child(scene, &p, 0);
  if (bubbles) paf_widget_set_show_alpha(bubbles, 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
  log_line("home: bubbles %p hidden\n", bubbles);

  void *bg = make_plane(plugin, scene, MKD_ID(1));
  if (bg) { set_size(bg, 960.0f, 544.0f); set_pos(bg, 0, 0); set_color(bg, BG_R, BG_G, BG_B, 1.0f); }
  // the selected game's art, full screen and a bit dimmed
  art = make_plane(plugin, scene, MKD_ID(5));
  if (art) { set_size(art, 960.0f, 544.0f); set_pos(art, 0, 0); paf_widget_set_show_alpha(art, 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0); }
  art_dim = make_plane(plugin, scene, MKD_ID(6));
  if (art_dim) { set_size(art_dim, 960.0f, 544.0f); set_pos(art_dim, 0, 0); set_color(art_dim, 0, 0, 0, 0.3f); paf_widget_set_show_alpha(art_dim, 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0); }


  // (recolouring the power dialog's / spinner's textures through Plugin::GetTexture changes only a
  // fresh copy, not what their widgets draw: recolor_texture() kept for later, not called)
  (void)recolor_texture;
  load_settings();
  load_apps();
  icon_pool = paf_default_surface_pool();
  // creation order = drawing order: frame, tiles, buttons, texts, then the corner masks on top
  frame_make(plugin, scene);
  spare_tiles = app_count + 16 < MAX_APPS ? app_count + 16 : MAX_APPS;  // room for new apps
  for (int i = 0; i < spare_tiles; i++) {
    tiles[i] = make_plane(plugin, scene, MKD_ID(0x100 + i));
    if (tiles[i]) { set_color(tiles[i], PLACEHOLDER); if (i >= app_count) set_pos(tiles[i], -2000.0f, 0); }  // until its icon loads
  }
  for (int m = 0; m < 2; m++) { rr_make(&mark_rr[m], plugin, scene, 9 + m, 1, 1, 1, 0.9f); rr_alpha(&mark_rr[m], 0); }
  rr_make(&play_rr, plugin, scene, 1, 0.95f, 0.95f, 0.97f, 1.0f);
  rr_place(&play_rr, SX(HUB_LEFT + PLAY_W / 2), SY(PLAY_TOP + PLAY_H / 2), PLAY_W, PLAY_H, PLAY_H / 2);
  rr_make(&more_rr, plugin, scene, 2, 0.16f, 0.17f, 0.21f, 0.75f);
  rr_place(&more_rr, SX(HUB_LEFT + PLAY_W + BUTTON_GAP + MORE_W / 2), SY(PLAY_TOP + PLAY_H / 2), MORE_W, PLAY_H, PLAY_H / 2);

  // top bar: tabs on the left, clock on the right
  rr_make(&top_hl, plugin, scene, 11, 1, 1, 1, 0.18f);
  rr_alpha(&top_hl, 0);
  void *la_tabs = paf_plugin_find("livearea_plugin");  // its centred style, as for the buttons
  tab_text[TAB_GAMES] = make_text(la_tabs ? la_tabs : plugin, scene, MKD_ID(0x10), la_tabs ? TEXT_BUTTON : TEXT_SMALL, TAB_GAMES_X - TAB_W / 2, 14, TAB_W, 34);
  if (tab_text[TAB_GAMES]) set_text(tab_text[TAB_GAMES], "Games");
  tab_text[TAB_MEDIA] = make_text(la_tabs ? la_tabs : plugin, scene, MKD_ID(0x11), la_tabs ? TEXT_BUTTON : TEXT_SMALL, TAB_MEDIA_X - TAB_W / 2, 14, TAB_W, 34);
  if (tab_text[TAB_MEDIA]) { set_text(tab_text[TAB_MEDIA], "Media"); set_color(tab_text[TAB_MEDIA], 0.6f, 0.62f, 0.68f, 1.0f); }
  battery_text = make_text(plugin, scene, MKD_ID(0x17), TEXT_SMALL, 775, 16, 90, 30);
  // profile: the PSN online id from ur0:user/00/np/myprofile.dat, its avatar from our assets
  SceUID pf = sceIoOpen("ur0:user/00/np/myprofile.dat", SCE_O_RDONLY, 0);
  if (pf >= 0) { sceIoRead(pf, online_id, 16); online_id[16] = 0; sceIoClose(pf); }
  avatar_widget = make_plane(plugin, scene, MKD_ID(0x1D));
  if (avatar_widget) { set_size(avatar_widget, AVATAR_S, AVATAR_S); set_pos(avatar_widget, SX(AVATAR_X + AVATAR_S / 2), SY(GEAR_Y + GEAR_S / 2)); paf_widget_set_show_alpha(avatar_widget, 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0); }
  log_line("profile: %s\n", online_id[0] ? online_id : "(no PSN account)");
  gear_widget = make_plane(plugin, scene, MKD_ID(0x1C));
  if (gear_widget) { set_size(gear_widget, GEAR_S, GEAR_S); set_pos(gear_widget, SX(GEAR_X + GEAR_S / 2), SY(GEAR_Y + GEAR_S / 2)); paf_widget_set_show_alpha(gear_widget, 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0); }
  clock_text = make_text(plugin, scene, MKD_ID(0x12), TEXT_SMALL, 865, 16, 90, 30);
  // the selected game: its name under the tile, and a big title with Play above the fold
  label_text = make_text(plugin, scene, MKD_ID(0x13), TEXT_SMALL, ROW_LEFT, ROW_TOP + TILE_SEL + 4, 220, 30);
  title_text = make_text(plugin, scene, MKD_ID(0x14), TEXT_TITLE, HUB_LEFT - 20, HUB_TITLE_TOP, 600, 50);
  // button labels centred in their pills (a centred style from LiveArea's resources)
  void *la = paf_plugin_find("livearea_plugin");
  play_text = make_text(la ? la : plugin, scene, MKD_ID(0x15), la ? TEXT_BUTTON : TEXT_BODY, HUB_LEFT, PLAY_TOP, PLAY_W, PLAY_H);
  if (play_text) set_text(play_text, "Play");
  more_text = make_text(la ? la : plugin, scene, MKD_ID(0x16), la ? TEXT_BUTTON : TEXT_BODY, HUB_LEFT + PLAY_W + BUTTON_GAP, PLAY_TOP - 4, MORE_W, PLAY_H);
  if (more_text) set_text(more_text, "...");
  meta_text = make_text(plugin, scene, MKD_ID(0x18), TEXT_SMALL, HUB_LEFT - 20, META_TOP, 480, 30);
  if (meta_text) set_color(meta_text, 0.75f, 0.77f, 0.82f, 1.0f);
  // trophy card (right): heading, percentage, bar, count
  rr_make(&card_rr, plugin, scene, 6, 0.05f, 0.06f, 0.09f, 0.55f);
  rr_place(&card_rr, SX(CARD_LEFT + CARD_W / 2), SY(CARD_TOP + CARD_H / 2), CARD_W, CARD_H, 16);
  rr_make(&bar_rr, plugin, scene, 7, 1.0f, 1.0f, 1.0f, 0.22f);
  rr_place(&bar_rr, SX(CARD_LEFT + CARD_W / 2), SY(CARD_TOP + 104), CARD_W - 2 * CARD_PAD, 10, 5);
  rr_make(&fill_rr, plugin, scene, 8, 0.30f, 0.56f, 1.0f, 1.0f);
  // TEXT_SMALL has a 20 px left margin of its own
  card_head = make_text(plugin, scene, MKD_ID(0x19), TEXT_SMALL, CARD_LEFT + CARD_PAD - 20, CARD_TOP + 16, CARD_W - CARD_PAD, 28);
  if (card_head) { set_text(card_head, "Trophies"); set_color(card_head, 0.7f, 0.72f, 0.78f, 1.0f); }
  card_pct = make_text(plugin, scene, MKD_ID(0x1A), TEXT_TITLE, CARD_LEFT + CARD_PAD, CARD_TOP + 42, CARD_W - 2 * CARD_PAD, 46);
  card_count = make_text(plugin, scene, MKD_ID(0x1B), TEXT_SMALL, CARD_LEFT + CARD_PAD - 20, CARD_TOP + 116, CARD_W - CARD_PAD, 28);
  if (card_count) set_color(card_count, 0.75f, 0.77f, 0.82f, 1.0f);

  // drawing order: the tiles' corner masks, then the quick menu over everything
  for (int slot = 0; slot < MASK_ALL; slot++)
    for (int c = 0; c < 4; c++) {
      masks[slot][c] = make_plane(plugin, scene, MKD_ID(0x400 + slot * 4 + c));
      if (masks[slot][c]) { set_size(masks[slot][c], 1, 1); set_pos(masks[slot][c], -2000.0f, 0); }
    }
  qm_build(plugin, scene);
  tab = TAB_GAMES;
  fill_tab();
  retarget();
  for (int i = 0; i < app_count; i++) cur[i] = target[i];
  frame_cur = frame_target;
  update_clock();
  int mode = sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);  // the left stick navigates too
  file_changed("ur0:shell/db/app.db", &app_db_time);       // remember the current versions
  file_changed(TROPHY_DB, &trophy_db_time);
  SceUID mt = sceKernelCreateThread("mkd_ps5shell_music", music_thread, 0x10000100, 0x2000, 0, 0, NULL);
  if (mt >= 0) sceKernelStartThread(mt, 0, NULL);
  log_line("home: analog sampling (was mode %d)\n", mode);
  built = 1;
  int r = paf_main_thread_register(on_frame, 0);  // the guard is cleared once it has run a while
  log_line("home: built, %d tiles, frame callback %d\n", app_count, r);
}

// ---------- hooks ----------
#define NID_PAGECLOSE_ID 0x3FE812F6  // Plugin::PageClose(IDParam const&, PageCloseParam const&)
#define NID_TEMPLATEOPEN 0xAB0DB9B0  // Plugin::TemplateOpen(Widget*, IDParam const&, TemplateOpenParam const&)
#define LIB_SCELIBKERNEL 0xCAE9ACE6
#define NID_SCEIOOPEN 0x6C60AC61
static tai_hook_ref_t template_ref, io_shell_ref, io_paf_ref;
static SceUID template_hook = -1, io_shell_hook = -1, io_paf_hook = -1;

// Diagnostics: which templates the shell opens (the power dialog is built from templates), and
// which app pictures get read (the splash shown while an app starts).
// The power dialog (hold the power button): power_manage_plugin opens a background template
// (0x26ED2778, plane 0xD97527FC) and a box of two 340x92 buttons (0xA50912E8: button
// 0x1F6BE8D9 + image button 0xDE1F6BE8; 0x0EFF7771: button 0x70DE1F6B + the same image button).
// Restyled in place, so the buttons keep working: a dark see-through background, and rounded
// pills instead of the Vita's gradient buttons (dark for Cancel, PlayStation blue for Power Off).
static void *pill_dark, *pill_blue;
// Finds a widget of a template: directly, through the template's top widget, or with FindChild's
// option 1 (searching deeper). Logs which way worked.
static void *find_in(void *parent, uint32_t via, uint32_t id, int *how) {
  paf_idparam a = idparam(via), b = idparam(id);
  void *w = paf_widget_find_child(parent, &b, 0);
  if (w) { *how = 1; return w; }
  void *top = paf_widget_find_child(parent, &a, 0);
  if (top && (w = paf_widget_find_child(top, &b, 0))) { *how = 2; return w; }
  if ((w = paf_widget_find_child(parent, &b, 1))) { *how = 3; return w; }
  *how = top ? -2 : -1;
  return 0;
}
// returns 1 once done (found)
static int restyle_child(void *parent, uint32_t via, uint32_t id, void *texture, int log) {
  int how = 0;
  void *w = find_in(parent, via, id, &how);
  if (log || w) log_line("power dialog: 0x%08X -> %p (way %d)\n", id, w, how);
  if (!w) return 0;
  if (texture) { set_texture(w, texture); set_color(w, 1, 1, 1, 1); }
  else set_color(w, 0.03f, 0.04f, 0.07f, 0.88f);  // the background
  return 1;
}

// The dialog's templates may still be building when TemplateOpen returns: keep trying for a
// second from the frame callback.
static void *pd_bg_parent, *pd_btn_parent;
static uint32_t pd_btn_id;
static int pd_tries, pd_bg_done, pd_btn_done, pd_img_done;
static void power_dialog_frame(void) {
  if (pd_tries <= 0) return;
  pd_tries--;
  int last = pd_tries == 0;
  if (pd_bg_parent && !pd_bg_done) pd_bg_done = restyle_child(pd_bg_parent, 0x7527FCCD, 0xD97527FC, 0, last);
  if (pd_btn_parent && !pd_btn_done) pd_btn_done = restyle_child(pd_btn_parent, 0xE8D97527, pd_btn_id, pill_dark, last);
  if (pd_btn_parent && !pd_img_done) pd_img_done = restyle_child(pd_btn_parent, 0xE8D97527, 0xDE1F6BE8, pill_blue, last);
}
static int template_open(void *plugin, void *parent, const paf_idparam *id, const void *param) {
  int r = TAI_CONTINUE(int, template_ref, plugin, parent, id, param);
  if (built != 1 || !id || !parent || plugin != paf_plugin_find("power_manage_plugin")) return r;
  if (id->hash == 0x26ED2778 || id->hash == 0xA50912E8 || id->hash == 0x0EFF7771) {
    int e = 0;
    if (!pill_dark) pill_dark = load_surface(pill_dark_png, sizeof(pill_dark_png), &e);
    if (!pill_blue) pill_blue = load_surface(pill_blue_png, sizeof(pill_blue_png), &e);
    if (id->hash == 0x26ED2778) { pd_bg_parent = parent; pd_bg_done = 0; }   // group > plane
    else { pd_btn_parent = parent; pd_btn_id = id->hash == 0xA50912E8 ? 0x1F6BE8D9 : 0x70DE1F6B; pd_btn_done = pd_img_done = 0; }  // box > buttons
    pd_tries = 0;  // (widget lookup doesn't find the dialog's widgets: textures are recoloured instead)
    log_line("power dialog: template 0x%08X opened, parent %p\n", id->hash, parent);
  }
  return r;
}
static int interesting(const char *path) {
  if (!path) return 0;
  for (const char *p = path; *p; p++)
    if (!sceClibStrncmp(p, "sce_sys", 7) || !sceClibStrncmp(p, "NPXS10015", 9)) return 1;
  return 0;
}
static SceUID io_open_shell(const char *path, int flags, SceMode mode) {
  SceUID r = TAI_CONTINUE(SceUID, io_shell_ref, path, flags, mode);
  if (built == 1 && interesting(path)) log_line("open (shell) %s -> 0x%08X\n", path, r);
  return r;
}
static SceUID io_open_paf(const char *path, int flags, SceMode mode) {
  SceUID r = TAI_CONTINUE(SceUID, io_paf_ref, path, flags, mode);
  if (built == 1 && interesting(path)) log_line("open (paf) %s -> 0x%08X\n", path, r);
  return r;
}

#define LIB_PAF_GRAPHICS 0xA070D6A7
#define NID_SURFACEPOOL_CTOR 0xEEC40427  // graph::SurfacePool::SurfacePool(void*, int, char const*, ...)
static tai_hook_ref_t pool_ctor_ref;
static SceUID pool_ctor_hook = -1;

// Remembers LiveArea's surface pool when the shell makes it.
static void *pool_ctor(void *self, void *mem, int size, const char *name, const void *opt, int type) {
  void *r = TAI_CONTINUE(void *, pool_ctor_ref, self, mem, size, name, opt, type);
  if (name && !sceClibStrncmp(name, "SceShellLiveareaSurfacePool", 32)) {
    livearea_pool = self;
    log_line("LiveArea pool: %p, %d KB\n", self, size >> 10);
  }
  return r;
}
static tai_hook_ref_t open_id_ref, close_id_ref;
static SceUID open_id_hook = -1, close_id_hook = -1;

static int *page_counter(void *plugin) {
  if (!plugin) return 0;
  if (plugin == paf_plugin_find("livearea_plugin")) return &livearea_pages;
  if (plugin == paf_plugin_find("impose_plugin")) return &impose_pages;
  return 0;
}

static void *page_open_id(void *plugin, const paf_idparam *id, const void *param) {
  uintptr_t ra = (uintptr_t)__builtin_return_address(0) & ~1u;
  void *scene = TAI_CONTINUE(void *, open_id_ref, plugin, id, param);
  void *topmenu = paf_plugin_find("topmenu_plugin");
  if (plugin && plugin == topmenu) {
    log_line("PageOpen(id 0x%08X) [topmenu] -> scene %p, called from %p\n", id ? id->hash : 0, scene, (void *)ra);
    if (id && id->hash == 0x5E9535B3) shell_base = ra - RA_HOME_PAGE;
    if (id && id->hash == 0x9F7C030D) shell_base2 = ra - RA_HOME_PAGE2;
    if (id && id->hash == 0x5E9535B3) build_home(plugin, scene);  // the bubble page
  }
  // the Vita status bar (indicator_plugin's page): hidden, our top bar replaces it
  // Only the 32 px bar (plane 0x3A375CEF) is hidden, so the notification pop-ups the indicator
  // opens from its templates (trophies, downloads, battery) still show.
  if (plugin && id && id->hash == 0xFFD7E3F0 && scene && plugin == paf_plugin_find("indicator_plugin") && find_empty_string()) {
    paf_idparam bar_id = idparam(0x3A375CEF);
    status_bar = paf_widget_find_child(scene, &bar_id, 0);
    if (!status_bar) paf_widget_set_show_alpha(scene, 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
    hide_status_bar();
    log_line("status bar: %s hidden\n", status_bar ? "bar" : "whole page");
  }
  if (built == 1 && id) log_line("page open 0x%08X plugin %p\n", id->hash, plugin);
  if (plugin && id && scene && (id->hash == LOCK_PAGE_BG || id->hash == LOCK_PAGE_GROUP) && built == 1 &&
      plugin == paf_plugin_find("power_manage_plugin") && find_unlock()) {
    if (id->hash == LOCK_PAGE_GROUP) {  // clock, notifications and the peel corner
      paf_widget_set_show_alpha(scene, 0.0f, 0, ANIM_SHOW_ALPHA, 0, 0.0f, 0);
      lock_open = 1;
      lock_frames = 0;
      if (qm_open) qm_show(0);
    } else {
      build_lock(plugin, scene);
    }
  }
  int *n = built == 1 ? page_counter(plugin) : 0;  // pages open since before our home screen don't count
  if (n && scene) { (*n)++; log_line("open 0x%08X: livearea %d impose %d\n", id ? id->hash : 0, livearea_pages, impose_pages); }
  return scene;
}

static void page_close_id(void *plugin, const paf_idparam *id, const void *param) {
  if (id && id->hash == LOCK_PAGE_GROUP) lock_open = 0;
  if (built == 1 && id) log_line("page close 0x%08X plugin %p\n", id->hash, plugin);
  int *n = page_counter(plugin);
  TAI_CONTINUE(void, close_id_ref, plugin, id, param);
  if (n && *n > 0) { (*n)--; log_line("close 0x%08X: livearea %d impose %d\n", id ? id->hash : 0, livearea_pages, impose_pages); }
}

// taiHEN starts us before SceShell has loaded PAF, so the shell's PAF imports aren't bound yet
// (TAI_ERROR_STUB_NOT_RESOLVED). Retry every millisecond until they are, well before the home
// screen opens.
#define TAI_ERROR_STUB_NOT_RESOLVED 0x9001000A

static int hook_when_ready(SceSize args, void *argp) {
  int tries = 0;
  while (!stopping && tries < 60000) {
    open_id_hook = taiHookFunctionImport(&open_id_ref, TAI_MAIN_MODULE, LIB_PAF_TOPLEVEL, NID_PAGEOPEN_ID, page_open_id);
    if (open_id_hook != (SceUID)TAI_ERROR_STUB_NOT_RESOLVED) break;
    tries++;
    sceKernelDelayThread(1000);
  }
  close_id_hook = taiHookFunctionImport(&close_id_ref, TAI_MAIN_MODULE, LIB_PAF_TOPLEVEL, NID_PAGECLOSE_ID, page_close_id);
  pool_ctor_hook = taiHookFunctionImport(&pool_ctor_ref, TAI_MAIN_MODULE, LIB_PAF_GRAPHICS, NID_SURFACEPOOL_CTOR, pool_ctor);
  log_line("hook SurfacePool ctor: 0x%08X\n", pool_ctor_hook);
  template_hook = taiHookFunctionImport(&template_ref, TAI_MAIN_MODULE, LIB_PAF_TOPLEVEL, NID_TEMPLATEOPEN, template_open);
  // (file-read hooks in the shell and PAF crashed the shell at boot: not used)
  (void)io_open_shell; (void)io_open_paf;
  log_line("hooks: TemplateOpen 0x%08X\n", template_hook);
  log_line("hooks: PageOpen 0x%08X after %d ms, PageClose 0x%08X\n", open_id_hook, tries, close_id_hook);
  return sceKernelExitDeleteThread(0);
}

int _start(SceSize args, void *argp) __attribute__((weak, alias("module_start")));
int module_start(SceSize args, void *argp) {
  log_line("--- mkd-ps5shell 0.16.3 loaded\n");
  skip_home = guard_tripped();
  if (skip_home) log_line("crash guard is set: home screen changes disabled this boot\n");
  SceUID t = sceKernelCreateThread("mkd_ps5shell_hook", hook_when_ready, 0x10000100, 0x1000, 0, 0, NULL);
  if (t >= 0) sceKernelStartThread(t, 0, NULL);
  else log_line("thread create failed 0x%08X\n", t);
  return SCE_KERNEL_START_SUCCESS;
}

int module_stop(SceSize args, void *argp) {
  stopping = 1;
  if (built == 1) paf_main_thread_unregister(on_frame, 0);
  if (open_id_hook >= 0) taiHookRelease(open_id_hook, open_id_ref);
  if (close_id_hook >= 0) taiHookRelease(close_id_hook, close_id_ref);
  if (pool_ctor_hook >= 0) taiHookRelease(pool_ctor_hook, pool_ctor_ref);
  if (template_hook >= 0) taiHookRelease(template_hook, template_ref);
  if (io_shell_hook >= 0) taiHookRelease(io_shell_hook, io_shell_ref);
  if (io_paf_hook >= 0) taiHookRelease(io_paf_hook, io_paf_ref);
  return SCE_KERNEL_STOP_SUCCESS;
}
