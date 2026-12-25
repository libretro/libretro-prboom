/* w_disc.c: the IWAD on a CD image, or in an archive.
 *
 * The ways in - ISO 9660 with 2048 bytes a sector or all 2352, the same
 * named by a .cue or .ccd sheet, ZIP, and libretro-common's RAR and 7z -
 * come to one list of files, of which one is taken: a wad, or a disc image
 * that is looked into in its turn.  Every number here comes from a file
 * that may be damaged, so each is held against the size of what it points
 * into. */

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <compat/posix_string.h>
#include <compat/strl.h>
#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include <streams/file_stream.h>
#ifdef HAVE_RAR
#include <rar/rrar_archive.h>
#endif
#ifdef HAVE_7ZIP
#include <7z/r7z_archive.h>
#endif

#include "doomtype.h"
#include "lprintf.h"
#include "m_swap.h"
#include "w_wad.h"
#include "w_disc.h"

#define SECTOR      2048
#define RAW_SECTOR  2352
#define CHUNK       65536
#define MAX_DISCS   32
#define MAX_WADS    64
#define MAX_DEPTH   8
#define MAX_ENTRIES 16384
#define NAME_ROOM   256

typedef struct
{
  char    *name;                    /* of the file, '#', of the wad */
  unsigned char *data;
  int      length;
} disc_t;

static disc_t discs[MAX_DISCS];
static int    num_discs;

/* A file that was found.  On a disc it is at a sector, in a ZIP at its
 * header, and has a number in the others. */
typedef struct
{
  char     name[NAME_ROOM];
  dbool    disc;                    /* an image of one, and not a wad */
  int64_t  at;
  uint32_t size, stored, crc;
  int      method, depth;
} found_t;

typedef enum { IS_DISC, IS_ZIP, IS_RAR, IS_7Z } kind_t;

typedef struct
{
  RFILE   *file;
  unsigned char *mem;               /* instead, for one out of an archive */
  dbool    lent;                    /* which is the archive's own */
  int64_t  size;                    /* of the file */
  int64_t  begin;                   /* where its first sector is */
  int      sector, skip;            /* bytes of one, and before its data */
  kind_t   kind;
  void    *archive;                 /* the reader of a RAR or 7z */
  found_t *wads;
  int      num_wads, entries;
} image_t;

static uint32_t rd16(const unsigned char *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t rd32(const unsigned char *p)
{
  return rd16(p) | (rd16(p + 2) << 16);
}

static dbool file_read(image_t *m, void *out, int64_t at, int64_t size)
{
  if (at < 0 || size < 0 || at > m->size || size > m->size - at)
    return FALSE;
  if (m->mem)
  {
    memcpy(out, m->mem + at, (size_t)size);
    return TRUE;
  }
  return filestream_seek(m->file, at, RETRO_VFS_SEEK_POSITION_START) == 0
      && filestream_read(m->file, out, size) == size;
}

static void image_close(image_t *m)
{
#ifdef HAVE_RAR
  if (m->kind == IS_RAR)
    rrar_archive_close((rrar_archive_t *)m->archive);
#endif
#ifdef HAVE_7ZIP
  if (m->kind == IS_7Z)
    r7z_archive_close((r7z_archive_t *)m->archive);
#endif
  if (m->file)
    filestream_close(m->file);
  if (!m->lent)
    free(m->mem);
  free(m->wads);
  memset(m, 0, sizeof(*m));
}

static dbool image_open(image_t *m, const char *path)
{
  memset(m, 0, sizeof(*m));
  m->file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
        RETRO_VFS_FILE_ACCESS_HINT_NONE);
  if (!m->file)
    return FALSE;
  m->size   = filestream_get_size(m->file);
  m->sector = SECTOR;
  return TRUE;
}

static const char *ext_of(const char *path)
{
  const char *dot = strrchr(path, '.');
  return dot && !strchr(dot, '/') && !strchr(dot, '\\') ? dot + 1 : "";
}

static dbool is_ext(const char *path, const char *ext)
{
  return !strcasecmp(ext_of(path), ext);
}

static void found_file(image_t *m, const char *name, size_t len, int depth,
                      int64_t at, uint32_t size, uint32_t stored,
                      uint32_t crc, int method)
{
  found_t *w;
  dbool    disc;

  if (len < 5 || len >= NAME_ROOM
      || size < sizeof(wadinfo_t) || size > 0x7fffffffu)
    return;
  /* only an archive has a disc in it */
  disc = strncasecmp(name + len - 4, ".wad", 4) != 0;
  if (disc && (m->kind == IS_DISC || size < 17 * SECTOR
        || (strncasecmp(name + len - 4, ".iso", 4)
          && strncasecmp(name + len - 4, ".img", 4)
          && strncasecmp(name + len - 4, ".bin", 4))))
    return;
  if (!m->wads)
    m->wads = (found_t *)malloc(MAX_WADS * sizeof(*m->wads));
  if (!m->wads || m->num_wads == MAX_WADS)
    return;
  w = &m->wads[m->num_wads++];
  memcpy(w->name, name, len);
  w->name[len] = 0;
  w->disc   = disc;
  w->depth  = depth;
  w->at     = at;
  w->size   = size;
  w->stored = stored;
  w->crc    = crc;
  w->method = method;
}

/* ---- ISO 9660 ---- */

static dbool iso_read(image_t *m, unsigned char *out, int64_t sector,
                      int64_t size)
{
  int64_t end = (size + SECTOR - 1) / SECTOR;

  if (sector < 0 || size < 0 || end > (m->size - m->begin) / m->sector)
    return FALSE;
  if (m->sector == SECTOR)
    return file_read(m, out, m->begin + sector * SECTOR, size);
  /* the raw sectors come a block at a time, and their data is kept */
  {
    unsigned char *raw = (unsigned char *)malloc(CHUNK);
    const int      at_once = CHUNK / m->sector;
    dbool          ok = raw != NULL;

    while (ok && size > 0)
    {
      int64_t n = (size + SECTOR - 1) / SECTOR;
      int     i;

      if (n > at_once)
        n = at_once;
      ok = file_read(m, raw, m->begin + sector * m->sector, n * m->sector);
      for (i = 0; ok && i < n; i++)
      {
        const int64_t bytes = size < SECTOR ? size : SECTOR;
        memcpy(out, raw + i * m->sector + m->skip, (size_t)bytes);
        out  += bytes;
        size -= bytes;
      }
      sector += n;
    }
    free(raw);
    return ok;
  }
}

/* Whether a file system begins at m->begin, with sectors of this size. */
static dbool iso_try(image_t *m, int sector, int skip)
{
  unsigned char id[6];

  m->sector = sector;
  m->skip   = skip;
  return file_read(m, id, m->begin + (int64_t)16 * sector + skip, sizeof(id))
      && id[0] == 1 && !memcmp(id + 1, "CD001", 5);
}

static dbool iso_find(image_t *m, int64_t begin)
{
  m->begin = begin;
  return iso_try(m, SECTOR, 0)      || iso_try(m, RAW_SECTOR, 16)
      || iso_try(m, RAW_SECTOR, 24) || iso_try(m, 2336, 8);
}

static void iso_directory(image_t *m, uint32_t sector, uint32_t size, int depth)
{
  unsigned char *dir;
  uint32_t       at = 0;

  if (depth > MAX_DEPTH || !size || size > 0x100000
      || !(dir = (unsigned char *)malloc(size)))
    return;
  if (!iso_read(m, dir, sector, size))
    size = 0;
  while (at < size && m->entries < MAX_ENTRIES)
  {
    const unsigned char *e = dir + at;
    uint32_t len = e[0], name;

    if (!len)                       /* none goes over a sector's end */
    {
      at = (at / SECTOR + 1) * SECTOR;
      continue;
    }
    if (len < 34 || len > size - at || (name = e[32]) > len - 33)
      break;
    m->entries++;
    at += len;
    if (name == 1 && e[33] < 2)     /* itself, and the one above */
      continue;
    if (e[25] & 2)
      iso_directory(m, rd32(e + 2), rd32(e + 10), depth + 1);
    else if (!(e[25] & 0x84))       /* in one piece, and no Mac's resources */
    {
      const char *s = (const char *)e + 33;
      uint32_t    n;
      for (n = 0; n < name && s[n] != ';'; n++)
        ;
      found_file(m, s, n, depth, rd32(e + 2), rd32(e + 10), 0, 0, 0);
    }
  }
  free(dir);
}

static dbool iso_list(image_t *m, int64_t begin)
{
  unsigned char root[34];

  if (!iso_find(m, begin)
      || !file_read(m, root, m->begin + (int64_t)16 * m->sector + m->skip + 156,
                    sizeof(root)))
    return FALSE;
  iso_directory(m, rd32(root + 2), rd32(root + 10), 0);
  return TRUE;
}

/* ---- .cue ---- */

/* A word of a line, or what is between its quotes. */
static const char *cue_word(const char *s, char *word, size_t size)
{
  size_t      n = 0;
  const char *end;

  while (*s == ' ' || *s == '\t')
    s++;
  end = *s == '"' ? strchr(++s, '"') : NULL;
  for (; *s && (end ? s < end : *s != ' ' && *s != '\t'); s++)
    if (n + 1 < size)
      word[n++] = *s;
  word[n] = 0;
  return end ? end + 1 : s;
}

/* A file beside another. */
static char *beside(const char *path, const char *name)
{
  const char *a = strrchr(path, '/'), *b = strrchr(path, '\\');
  size_t      dir = a > b ? (size_t)(a - path) + 1
                  : b ? (size_t)(b - path) + 1 : 0;
  char       *out = (char *)malloc(dir + strlen(name) + 1);

  if (out)
  {
    memcpy(out, path, dir);
    strcpy(out + dir, name);
  }
  return out;
}

/* The image a sheet names; or the one that is called as the sheet is, for
 * a sheet whose image was given another name since. */
static dbool cue_image(image_t *m, const char *sheet, char *name)
{
  static const char *const exts[] = { "bin", "iso", "img", "BIN", "ISO", "IMG" };
  size_t i, stem;
  char  *path, *s;
  dbool  ok;

  for (s = name; *s; s++)
    if (*s == '\\')
      *s = '/';
  s    = strrchr(name, '/');
  s    = s ? s + 1 : name;
  path = *s ? beside(sheet, s) : NULL;
  ok   = path && image_open(m, path);
  free(path);
  stem = strlen(sheet) - strlen(ext_of(sheet));
  for (i = 0; !ok && i < sizeof(exts) / sizeof(exts[0]); i++)
  {
    if (!(path = (char *)malloc(stem + 4)))
      break;
    memcpy(path, sheet, stem);
    strcpy(path + stem, exts[i]);
    ok = image_open(m, path);
    free(path);
  }
  return ok;
}

/* Opens the file system of the sheet's first track of data. */
static dbool cue_list(image_t *m, const char *path)
{
  image_t sheet;
  char   *text = NULL, *line, *next;
  char    word[32], name[512];
  dbool   ok = FALSE, data = FALSE;
  int     bytes = 0;
  int64_t at = 0;                   /* in the file, of `frame` */
  long    frame = 0;

  name[0] = 0;
  if (!image_open(&sheet, path))
    return FALSE;
  if (sheet.size > 0 && sheet.size < 0x40000
      && (text = (char *)malloc((size_t)sheet.size + 1)))
  {
    text[sheet.size] = 0;
    if (!file_read(&sheet, text, 0, sheet.size))
      text[0] = 0;
  }
  image_close(&sheet);

  for (line = text; line && *line && !ok; line = next)
  {
    const char *rest;

    next = line + strcspn(line, "\r\n");
    while (*next == '\r' || *next == '\n')
      *next++ = 0;
    if (!strncmp(line, "\357\273\277", 3))
      line += 3;
    rest = cue_word(line, word, sizeof(word));
    if (!strcasecmp(word, "FILE"))
    {
      cue_word(rest, name, sizeof(name));
      at    = 0;
      frame = 0;
      bytes = 0;
      data  = FALSE;
    }
    else if (!strcasecmp(word, "TRACK"))
    {
      const char *slash;
      rest = cue_word(rest, word, sizeof(word));
      cue_word(rest, word, sizeof(word));
      data  = strcasecmp(word, "AUDIO") != 0;
      slash = strchr(word, '/');
      /* what is before this track is as long as the last one's sectors */
      if (!bytes)
        bytes = data && slash ? atoi(slash + 1) : RAW_SECTOR;
    }
    else if (!strcasecmp(word, "INDEX") && name[0])
    {
      const char *p;
      long mm, ss, ff, now;
      int  index;

      rest  = cue_word(rest, word, sizeof(word));
      index = atoi(word);
      cue_word(rest, word, sizeof(word));
      mm = strtol(word, NULL, 10);
      p  = strchr(word, ':');
      ss = p ? strtol(++p, NULL, 10) : 0;
      p  = p ? strchr(p, ':') : NULL;
      ff = p ? strtol(p + 1, NULL, 10) : 0;
      if (mm < 0 || mm > 999 || ss < 0 || ss > 59 || ff < 0 || ff > 74)
        continue;
      now = (mm * 60 + ss) * 75 + ff;
      if (now < frame)
        continue;
      at   += (int64_t)(now - frame) * bytes;
      frame = now;
      if (index == 1 && data)
      {
        if (cue_image(m, path, name) && !(ok = iso_list(m, at)))
          image_close(m);
        data = FALSE;
      }
    }
  }
  free(text);
  return ok;
}

/* A sheet of either kind.  CloneCD's names no file: it is beside it, and
 * its data comes first or there is none. */
static dbool sheet_list(image_t *m, const char *path)
{
  char none[1] = "";

  if (is_ext(path, "cue"))
    return cue_list(m, path);
  if (!cue_image(m, path, none))
    return FALSE;
  if (iso_list(m, 0))
    return TRUE;
  image_close(m);
  return FALSE;
}

static dbool is_sheet(const char *path)
{
  return is_ext(path, "cue") || is_ext(path, "ccd");
}

/* ---- ZIP ---- */

/* Where the file's own name begins, and how many directories down it is. */
static size_t base_name(const char *name, size_t len, int *depth)
{
  size_t base = 0, i;

  *depth = 0;
  for (i = 0; i < len; i++)
    if (name[i] == '/' || name[i] == '\\')
    {
      base = i + 1;
      ++*depth;
    }
  return base;
}

static dbool zip_list(image_t *m)
{
  unsigned char *tail, *dir = NULL;
  int64_t        room = m->size < 22 + 65535 ? m->size : 22 + 65535, i;
  uint32_t       size = 0, at = 0;

  m->kind = IS_ZIP;
  if (room < 22 || !(tail = (unsigned char *)malloc((size_t)room)))
    return FALSE;
  if (file_read(m, tail, m->size - room, room))
    for (i = room - 22; i >= 0; i--)
      if (rd32(tail + i) == 0x06054b50u)
      {
        const uint32_t from = rd32(tail + i + 16);
        size = rd32(tail + i + 12);
        if ((int64_t)from + size <= m->size && size
            && (dir = (unsigned char *)malloc(size))
            && !file_read(m, dir, from, size))
          size = 0;
        break;
      }
  free(tail);
  if (!dir)
    return FALSE;
  while (size - at >= 46 && rd32(dir + at) == 0x02014b50u
      && m->entries < MAX_ENTRIES * 4)
  {
    const unsigned char *e = dir + at;
    const char *name = (const char *)e + 46;
    const uint32_t len = rd16(e + 28);
    const uint32_t all = 46 + len + rd16(e + 30) + rd16(e + 32);
    const int method = (int)rd16(e + 10);
    size_t base;
    int depth;

    if (all > size - at)
      break;
    m->entries++;
    at += all;
    base = base_name(name, len, &depth);
    /* neither one with a password nor one packed some other way */
    if (!(rd16(e + 8) & 1) && (method == 0 || method == 8))
      found_file(m, name + base, len - base, depth, rd32(e + 42),
                rd32(e + 24), rd32(e + 20), rd32(e + 16), method);
  }
  free(dir);
  return TRUE;
}

/* The first `size` bytes of a member, or all of it, which then is held
 * against its sum. */
static dbool zip_read(image_t *m, const found_t *w, unsigned char *out,
                      uint32_t size)
{
  unsigned char  head[30], *in;
  int64_t        at;
  uint32_t       left = w->stored, got = 0;
  void          *z;
  int            r = RDEFLATE_PROCESS_NEXT;

  if (!file_read(m, head, w->at, sizeof(head)) || rd32(head) != 0x04034b50u)
    return FALSE;
  at = w->at + 30 + rd16(head + 26) + rd16(head + 28);
  if (w->method == 0)
  {
    if (w->stored != w->size || !file_read(m, out, at, size))
      return FALSE;
    got = size;
  }
  else
  {
    in = (unsigned char *)malloc(CHUNK);
    z  = rinflate_new(-15);
    if (z)
      rinflate_set_out(z, out, size);
    while (in && z && got < size && left && r == RDEFLATE_PROCESS_NEXT)
    {
      const uint32_t n = left < CHUNK ? left : CHUNK;
      size_t used = 0, wrote = 0;

      if (!file_read(m, in, at, n))
        break;
      rinflate_set_in(z, in, n);
      r     = rinflate_process(z, &used, &wrote);
      got  += (uint32_t)wrote;
      at   += n;
      left -= n;
    }
    if (z)
      rinflate_free(z);
    free(in);
  }
  return got == size
      && (size < w->size || encoding_crc32(0, out, size) == w->crc);
}

/* ---- RAR and 7z ---- */

#if defined(HAVE_RAR) || defined(HAVE_7ZIP)
static int64_t archive_read(void *ud, uint64_t off, void *dst, size_t len)
{
  image_t *m = (image_t *)ud;

  if (off >= (uint64_t)m->size)
    return 0;
  if (len > (uint64_t)m->size - off)
    len = (size_t)((uint64_t)m->size - off);
  return file_read(m, dst, (int64_t)off, (int64_t)len) ? (int64_t)len : -1;
}
#endif

#ifdef HAVE_RAR
static dbool rar_list(image_t *m)
{
  rrar_archive_t *a = NULL;
  uint32_t        i, n;

  if (rrar_archive_open_read(&a, (uint64_t)m->size, archive_read, m) != RRAR_OK)
    return FALSE;
  m->kind    = IS_RAR;
  m->archive = a;
  n          = rrar_archive_num_entries(a);
  for (i = 0; i < n; i++)
  {
    const rrar_entry_t *e = rrar_archive_entry(a, i);
    int    depth;
    size_t base = base_name(e->name, e->name_len, &depth);

    if (!e->is_dir && e->supported && e->size <= 0x7fffffffu)
      found_file(m, e->name + base, e->name_len - base, depth, i,
                 (uint32_t)e->size, 0, 0, 0);
  }
  return TRUE;
}
#endif

#ifdef HAVE_7ZIP
static dbool sevenzip_list(image_t *m)
{
  r7z_archive_t *a = NULL;
  uint32_t       i, n;

  if (r7z_archive_open_read(&a, (uint64_t)m->size, archive_read, m) != R7Z_OK)
    return FALSE;
  m->kind    = IS_7Z;
  m->archive = a;
  n          = r7z_archive_num_entries(a);
  for (i = 0; i < n; i++)
  {
    const r7z_entry_t *e = r7z_archive_entry(a, i);
    char   name[NAME_ROOM];
    size_t len = 0, base;
    int    depth;

    if (e->is_dir || !e->name || e->size > 0x7fffffffu)
      continue;
    /* a wad's name is told by, and shown in, ASCII */
    for (; e->name[len] && len + 1 < sizeof(name); len++)
      name[len] = e->name[len] < 128 ? (char)e->name[len] : '_';
    if (e->name[len])
      continue;
    base = base_name(name, len, &depth);
    found_file(m, name + base, len - base, depth, i, (uint32_t)e->size, 0, 0, 0);
  }
  return TRUE;
}
#endif

/* The whole of a file, checked where there is a sum to check it by. */
static unsigned char *whole_file(image_t *m, const found_t *w)
{
  unsigned char *data = NULL;
  dbool          ok = FALSE;

#ifdef HAVE_7ZIP
  if (m->kind == IS_7Z)
  {
    size_t len = 0;
    if (r7z_archive_extract_detach((r7z_archive_t *)m->archive,
          (uint32_t)w->at, &data, &len) != R7Z_OK)
      return NULL;
    if (len == w->size)
      return data;
    free(data);
    return NULL;
  }
#endif
  if (!(data = (unsigned char *)malloc(w->size)))
    return NULL;
  switch (m->kind)
  {
    case IS_DISC:
      ok = iso_read(m, data, w->at, w->size);
      break;
    case IS_ZIP:
      ok = zip_read(m, w, data, w->size);
      break;
#ifdef HAVE_RAR
    case IS_RAR:
      ok = rrar_archive_extract_to((rrar_archive_t *)m->archive,
          (uint32_t)w->at, data, w->size, NULL) == RRAR_OK;
      break;
#endif
    default:
      break;
  }
  if (ok)
    return data;
  free(data);
  return NULL;
}

/* A disc in an archive.  A 7z has it unpacked already, with whatever else
 * was packed along, and lends it. */
static void image_in(image_t *m, const found_t *w, image_t *disc)
{
  memset(disc, 0, sizeof(*disc));
  disc->sector = SECTOR;
  disc->size   = w->size;
#ifdef HAVE_7ZIP
  if (m->kind == IS_7Z)
  {
    const uint8_t *data = NULL;
    size_t         len  = 0;

    if (r7z_archive_entry_borrow((r7z_archive_t *)m->archive,
          (uint32_t)w->at, &data, &len) == R7Z_OK && len == w->size)
      disc->mem = (unsigned char *)data;
    disc->lent = TRUE;
    return;
  }
#endif
  disc->mem = whole_file(m, w);
}

/* ---- which wad ---- */

/* In the order they are looked for on a disk (d_main.c), then the others. */
static const char *const games[] =
{
  "doom2.wad", "doom2f.wad", "plutonia.wad", "tnt.wad", "freedoom2.wad",
  "doom.wad", "doomu.wad", "freedoom1.wad", "freedoom.wad",
  "heretic.wad", "hexen.wad", "hacx.wad", "chex3.wad", "chex.wad",
  "blasphem.wad", "heretic1.wad", "doom1.wad"
};

#define NUM_GAMES ((int)(sizeof(games) / sizeof(games[0])))

/* Its first bytes without the rest, where that is less work. */
static dbool wad_magic(image_t *m, const found_t *w, unsigned char *out)
{
  if (m->kind == IS_DISC)
    return iso_read(m, out, w->at, 4);
  if (m->kind == IS_ZIP)
    return zip_read(m, w, out, 4);
  memcpy(out, "IWAD", 4);           /* the whole is asked instead */
  return TRUE;
}

/* Whether it is a game, and no add-on.  Chex Quest is one and says it is a
 * PWAD; its disc has another copy, for the Macintosh, called doom.wad. */
static dbool magic_is_game(const unsigned char *magic, const char *name)
{
  return !memcmp(magic, "IWAD", 4)
      || (!memcmp(magic, "PWAD", 4) && !strcasecmp(name, "chex.wad"));
}

/* A file of a disc that is in memory is moved to where the disc begins, a
 * sector after the other, and what is left of the disc is let go: it and
 * the file would else be there both. */
static unsigned char *disc_to_file(image_t *m, const found_t *w)
{
  unsigned char *data = m->mem, *out = data, *less;
  const int64_t  from = m->begin + w->at * m->sector + m->skip;
  int64_t        size = w->size, at;

  if ((size + SECTOR - 1) / SECTOR > (m->size - m->begin) / m->sector - w->at)
    return NULL;
  for (at = from; size > 0; at += m->sector, size -= SECTOR, out += SECTOR)
    memmove(out, data + at, (size_t)(size < SECTOR ? size : SECTOR));
  m->mem  = NULL;
  m->size = 0;
  less    = (unsigned char *)realloc(data, w->size);
  return less ? less : data;
}

/* So much of a disc's file, from somewhere in it. */
static dbool disc_part(image_t *m, const found_t *w, void *out, int64_t at,
                       int64_t size)
{
  const int64_t  first = at / SECTOR, skip = at % SECTOR;
  unsigned char *part;
  dbool          ok;

  if (at < 0 || size < 0 || at + size > (int64_t)w->size)
    return FALSE;
  part = (unsigned char *)malloc((size_t)(skip + size + 1));
  ok   = part && iso_read(m, part, w->at + first, skip + size);
  if (ok)
    memcpy(out, part + skip, (size_t)size);
  free(part);
  return ok;
}

/* A whole wad; and one that is a game has a palette.  It is all in `data`,
 * or on the disc that is in memory. */
static dbool wad_is_whole(image_t *m, const found_t *w,
                          const unsigned char *data, dbool game)
{
  const int64_t  length = w->size;
  wadinfo_t      header;
  filelump_t     lump;
  unsigned char *dir = NULL;
  int64_t        num, at;
  dbool          playpal = !game;

  if (data)
    memcpy(&header, data, sizeof(header));
  else if (!disc_part(m, w, &header, 0, sizeof(header)))
    return FALSE;
  num = LONG(header.numlumps);
  at  = LONG(header.infotableofs);
  if (num < 0 || at < (int64_t)sizeof(header)
      || at + num * (int64_t)sizeof(lump) > length)
    return FALSE;
  if (!data)
  {
    dir = (unsigned char *)malloc((size_t)num * sizeof(lump) + 1);
    if (!dir || !disc_part(m, w, dir, at, num * (int64_t)sizeof(lump)))
    {
      free(dir);
      return FALSE;
    }
  }
  else
    data += at;
  for (at = 0; num > 0; num--, at += sizeof(lump))
  {
    memcpy(&lump, (dir ? dir : data) + at, sizeof(lump));
    lump.filepos = LONG(lump.filepos);
    lump.size    = LONG(lump.size);
    if (lump.size && (lump.size < 0 || lump.filepos < 0
          || (int64_t)lump.filepos + lump.size > length))
      break;
    if (!strncmp(lump.name, "PLAYPAL", 8))
      playpal = TRUE;
  }
  free(dir);
  return !num && playpal;
}

static int game_rank(const char *name, const char *const *names, int count)
{
  int i;
  for (i = 0; i < count; i++)
    if (!strcasecmp(name, names[i]))
      break;
  return i;
}

/* What is asked for: a game, one of `names` when there are any; or, with
 * `mod`, the largest add-on. */
typedef struct
{
  const char *const *names;
  int   count;
  dbool mod;
} want_t;

/* The best that has not been looked at yet. */
static found_t *best_file(image_t *m, const want_t *want, dbool disc)
{
  found_t *best = NULL;
  int      i, best_rank = 0;

  for (i = 0; i < m->num_wads; i++)
  {
    found_t *w = &m->wads[i];
    int      rank = 0;

    if (!w->size || w->disc != disc)
      continue;
    if (!disc && !want->mod)
    {
      rank = want->names ? game_rank(w->name, want->names, want->count)
                         : game_rank(w->name, games, NUM_GAMES);
      if (want->names && rank == want->count)
        continue;
    }
    if (!best || rank < best_rank
        || (rank == best_rank && (want->mod || disc ? w->size > best->size
                                                    : w->depth < best->depth)))
    {
      best      = w;
      best_rank = rank;
    }
  }
  return best;
}

static unsigned char *take_wad(image_t *m, const want_t *want, char *name,
                               int *length)
{
  found_t *w;

  while ((w = best_file(m, want, FALSE)))
  {
    found_t        whole = *w;
    unsigned char  magic[4], *data = NULL;

    if (!wad_magic(m, w, magic) || (!want->mod && !magic_is_game(magic, w->name)))
    {
      w->size = 0;                  /* the next best, then */
      continue;
    }
    w->size = 0;
    if (m->mem && !m->lent)         /* a disc: gone, once this is taken */
    {
      if (wad_is_whole(m, &whole, NULL, !want->mod))
        data = disc_to_file(m, &whole);
    }
    else if ((data = whole_file(m, &whole))
        && (!(want->mod ? !memcmp(data, "PWAD", 4) || !memcmp(data, "IWAD", 4)
                        : magic_is_game(data, whole.name))
          || !wad_is_whole(m, &whole, data, !want->mod)))
    {
      free(data);
      continue;
    }
    if (data)
    {
      strcpy(name, whole.name);
      *length = (int)whole.size;
      return data;
    }
    lprintf(LO_WARN, "W_OpenDisc: %s is damaged\n", w->name);
  }
  /* An archive may have the disc in it that the game is on. */
  while (!want->mod && (w = best_file(m, want, TRUE)))
  {
    image_t        disc;
    unsigned char *data = NULL;

    image_in(m, w, &disc);
    w->size = 0;
    if (disc.mem && iso_list(&disc, 0))
      data = take_wad(&disc, want, name, length);
    image_close(&disc);
    if (data)
      return data;
  }
  return NULL;
}

dbool W_IsDisc(const char *path)
{
  image_t m;
  dbool   disc;

  if (is_sheet(path))
    return TRUE;
  if (!image_open(&m, path))
    return FALSE;
  disc = iso_find(&m, 0);
  image_close(&m);
  return disc;
}

/* Lists what is in the file, if it is of a kind known here. */
static dbool list_files(image_t *m, const char *path)
{
  unsigned char magic[8];
  dbool         ok = FALSE;

  if (is_sheet(path))
    return sheet_list(m, path);
  if (!image_open(m, path))
    return FALSE;
  if (file_read(m, magic, 0, sizeof(magic)))
  {
    if (!memcmp(magic, "PK\3\4", 4))
      /* a mod's archive is one whatever wads it has */
      ok = !is_ext(path, "pk3") && !is_ext(path, "ipk3") && zip_list(m);
#ifdef HAVE_RAR
    else if (!memcmp(magic, "Rar!\x1a\7", 6))
      ok = rar_list(m);
#endif
#ifdef HAVE_7ZIP
    else if (!memcmp(magic, "7z\xbc\xaf\x27\x1c", 6))
      ok = sevenzip_list(m);
#endif
    else if (memcmp(magic, "IWAD", 4) && memcmp(magic, "PWAD", 4))
      ok = iso_list(m, 0);
  }
  if (!ok)
    image_close(m);
  return ok;
}

static const char *open_wad(const char *path, want_t want)
{
  image_t        m;
  unsigned char *data = NULL;
  char           name[NAME_ROOM], *file;
  const char    *one[1], *mark;
  disc_t        *d;
  int            length = 0;
  dbool          ok;

  if (num_discs == MAX_DISCS || !(file = strdup(path)))
    return NULL;
  ok = list_files(&m, file);
  if (!ok && !want.names && (mark = strrchr(path, '#')) && mark[1])
  {
    file[mark - path] = 0;
    one[0]     = mark + 1;
    want.names = one;
    want.count = 1;
    ok = list_files(&m, file);
  }
  if (ok)
  {
    data = take_wad(&m, &want, name, &length);
    image_close(&m);
  }
  d       = &discs[num_discs];
  d->name = data ? (char *)malloc(strlen(file) + strlen(name) + 2) : NULL;
  if (!d->name)
  {
    free(data);
    free(file);
    return NULL;
  }
  d->data   = data;
  d->length = length;
  strcpy(d->name, file);
  strcat(d->name, "#");
  strcat(d->name, name);
  free(file);
  num_discs++;
  lprintf(LO_INFO, "W_OpenDisc: %s, %d bytes\n", d->name, length);
  return d->name;
}

const char *W_OpenDisc(const char *path, const char *const *names, int count)
{
  want_t want;

  want.names = names;
  want.count = count;
  want.mod   = FALSE;
  return open_wad(path, want);
}

const char *W_OpenPackedMod(const char *path)
{
  want_t want;

  want.names = NULL;
  want.count = 0;
  want.mod   = TRUE;
  return open_wad(path, want);
}

const unsigned char *W_DiscWad(const char *name, int *length)
{
  int i;

  for (i = 0; name && i < num_discs; i++)
    if (!strcmp(discs[i].name, name))
    {
      if (length)
        *length = discs[i].length;
      return discs[i].data;
    }
  return NULL;
}

static void close_disc(int i)
{
  free(discs[i].name);
  free(discs[i].data);
  discs[i] = discs[--num_discs];
  memset(&discs[num_discs], 0, sizeof(discs[0]));
}

void W_CloseDisc(const char *name)
{
  int i;

  for (i = 0; name && i < num_discs; i++)
    if (!strcmp(discs[i].name, name))
    {
      close_disc(i);
      return;
    }
}

void W_CloseDiscs(void)
{
  while (num_discs)
    close_disc(num_discs - 1);
}
