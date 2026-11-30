// Read-only reader for the shell's app database (ur0:shell/db/app.db, SQLite 3), just enough to
// list the home screen's apps: tbl_appinfo_icon (pageId, pos, iconPath, title, type, command,
// titleId, ...) and tbl_appinfo_page (pageId, pageNo, ...). The shell's own SQLite is a private
// library (SceSqliteVsh), so we walk the file format ourselves: table B-trees, records, varints.
// Rows that spill into overflow pages are followed (up to DB_ROW_MAX bytes).
#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <stdint.h>

#define DB_PAGE_MAX 8192
#define DB_DEPTH 6
#define DB_ROW_MAX 4096

typedef struct {
  SceUID fd;
  int page_size;
  int usable;  // page size minus the reserved bytes at the end of each page
  uint8_t page[DB_DEPTH][DB_PAGE_MAX];
  uint8_t ovf[DB_PAGE_MAX];
  uint8_t row[DB_ROW_MAX];
} appdb;

// A decoded record column: integer, text (not NUL-terminated) or NULL.
typedef struct { int type; int64_t i; const char *s; int len; } db_col;  // type: 0 null, 1 int, 2 text, 3 blob

static int db_read_page(appdb *db, int no, int depth) {
  if (depth >= DB_DEPTH || no < 1) return -1;
  if (sceIoLseek(db->fd, (SceOff)(no - 1) * db->page_size, SCE_SEEK_SET) < 0) return -1;
  return sceIoRead(db->fd, db->page[depth], db->page_size) == db->page_size ? 0 : -1;
}

static int db_open(appdb *db, const char *path) {
  db->fd = sceIoOpen(path, SCE_O_RDONLY, 0);
  if (db->fd < 0) return db->fd;
  uint8_t h[100];
  if (sceIoRead(db->fd, h, 100) != 100 || sceClibMemcmp(h, "SQLite format 3", 15)) { sceIoClose(db->fd); return -1; }
  int ps = (h[16] << 8) | h[17];
  if (ps == 1) ps = 65536;
  if (ps < 512 || ps > DB_PAGE_MAX) { sceIoClose(db->fd); return -2; }
  db->page_size = ps;
  db->usable = ps - h[20];
  return 0;
}

static void db_close(appdb *db) { if (db->fd >= 0) sceIoClose(db->fd); db->fd = -1; }

static int db_varint(const uint8_t *p, const uint8_t *end, int64_t *out) {
  uint64_t v = 0;
  for (int i = 0; i < 9 && p + i < end; i++) {
    if (i == 8) { v = (v << 8) | p[i]; *out = (int64_t)v; return 9; }
    v = (v << 7) | (p[i] & 0x7F);
    if (!(p[i] & 0x80)) { *out = (int64_t)v; return i + 1; }
  }
  return 0;
}

// Decodes up to `max` columns of a record payload.
static int db_record(const uint8_t *rec, int len, db_col *cols, int max) {
  const uint8_t *end = rec + len;
  int64_t hlen;
  int n = db_varint(rec, end, &hlen);
  if (!n || hlen > len) return 0;
  const uint8_t *h = rec + n, *hend = rec + hlen, *body = hend;
  int count = 0;
  while (h < hend && count < max) {
    int64_t st;
    int k = db_varint(h, hend, &st);
    if (!k) break;
    h += k;
    db_col *c = &cols[count++];
    c->type = 0; c->i = 0; c->s = 0; c->len = 0;
    int size = 0;
    if (st >= 1 && st <= 6) {
      static const int sizes[] = { 0, 1, 2, 3, 4, 6, 8 };
      size = sizes[st];
      if (body + size > end) return count - 1;
      int64_t v = (body[0] & 0x80) ? -1 : 0;
      for (int b = 0; b < size; b++) v = (v << 8) | body[b];
      c->type = 1; c->i = v;
    } else if (st == 8 || st == 9) {
      c->type = 1; c->i = st == 9;
    } else if (st >= 12) {
      size = (int)((st - (st & 1 ? 13 : 12)) / 2);
      if (body + size > end) return count - 1;
      c->type = st & 1 ? 2 : 3; c->s = (const char *)body; c->len = size;
    }
    body += size;
  }
  return count;
}

typedef void (*db_row_fn)(int64_t rowid, db_col *cols, int ncols, void *ud);

// Walks a table B-tree from `root`, calling fn for each row (local payloads only).
static int db_walk(appdb *db, int root, int depth, db_row_fn fn, void *ud) {
  if (db_read_page(db, root, depth) < 0) return -1;
  uint8_t *pg = db->page[depth];
  int off = root == 1 ? 100 : 0;
  int kind = pg[off];
  int ncells = (pg[off + 3] << 8) | pg[off + 4];
  int hdr = kind == 0x05 ? 12 : 8;
  if (kind == 0x05) {  // interior table page: children, then the right-most child
    for (int i = 0; i < ncells; i++) {
      int cp = (pg[off + hdr + i * 2] << 8) | pg[off + hdr + i * 2 + 1];
      int child = (pg[cp] << 24) | (pg[cp + 1] << 16) | (pg[cp + 2] << 8) | pg[cp + 3];
      if (db_walk(db, child, depth + 1, fn, ud) < 0) return -1;
    }
    int right = (pg[off + 8] << 24) | (pg[off + 9] << 16) | (pg[off + 10] << 8) | pg[off + 11];
    return db_walk(db, right, depth + 1, fn, ud);
  }
  if (kind != 0x0D) return -1;  // not a table leaf
  int u = db->usable, max_local = u - 35;
  for (int i = 0; i < ncells; i++) {
    pg = db->page[depth];  // (unchanged: overflow pages go to their own buffer)
    int cp = (pg[off + hdr + i * 2] << 8) | pg[off + hdr + i * 2 + 1];
    const uint8_t *p = pg + cp, *end = pg + db->page_size;
    int64_t plen, rowid;
    int k = db_varint(p, end, &plen); if (!k) continue; p += k;
    k = db_varint(p, end, &rowid); if (!k) continue; p += k;
    const uint8_t *rec = p;
    if (plen > max_local) {
      // SQLite's split: K = M + (P - M) % (U - 4) bytes stay on the page if that fits, else M
      int m = ((u - 12) * 32 / 255) - 23, kk = m + (int)((plen - m) % (u - 4));
      int local = kk <= max_local ? kk : m;
      if (plen > DB_ROW_MAX || p + local + 4 > end) continue;
      sceClibMemcpy(db->row, p, local);
      int got = local, next = (p[local] << 24) | (p[local + 1] << 16) | (p[local + 2] << 8) | p[local + 3];
      while (got < plen && next) {
        if (sceIoLseek(db->fd, (SceOff)(next - 1) * db->page_size, SCE_SEEK_SET) < 0 ||
            sceIoRead(db->fd, db->ovf, db->page_size) != db->page_size) break;
        int take = u - 4;
        if (take > plen - got) take = (int)(plen - got);
        sceClibMemcpy(db->row + got, db->ovf + 4, take);
        got += take;
        next = (db->ovf[0] << 24) | (db->ovf[1] << 16) | (db->ovf[2] << 8) | db->ovf[3];
      }
      if (got < plen) continue;
      rec = db->row;
    } else if (p + plen > end) continue;
    db_col cols[48];
    int n = db_record(rec, (int)plen, cols, 48);
    fn(rowid, cols, n, ud);
  }
  return 0;
}

// sqlite_master rows: type, name, tbl_name, rootpage, sql.
typedef struct { const char *name; int root; } db_find;
static void db_find_row(int64_t rowid, db_col *c, int n, void *ud) {
  db_find *f = ud;
  int len = sceClibStrnlen(f->name, 64);
  if (n >= 4 && c[0].type == 2 && c[0].len == 5 && !sceClibMemcmp(c[0].s, "table", 5) &&
      c[1].type == 2 && c[1].len == len && !sceClibMemcmp(c[1].s, f->name, len) && c[3].type == 1)
    f->root = (int)c[3].i;
}

static int db_table_root(appdb *db, const char *name) {
  db_find f = { name, 0 };
  db_walk(db, 1, 0, db_find_row, &f);
  return f.root;
}
