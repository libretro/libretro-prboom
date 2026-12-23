/* The SC-55/SC-88 player's flush never waits for its worker.
 *
 * A song change flushes both queues.  The caller used to wait for the
 * worker to acknowledge, on a timed wait; it now carries on at once and
 * the worker sorts old from new by the epoch each event carries.  This
 * drives the player with a stand-in unit (no ROMs) and checks that
 *
 *   - a song started while the worker is held inside the unit still
 *     gets its whole channel reset once the worker is let go (a caller
 *     that gives up waiting and carries on loses it);
 *   - the same holds after a burst of song changes.
 *
 * Built twice: with the worker thread, and inline (SC55_NO_THREAD).
 * Nothing here reads a clock; a wait is a bounded count of renders. */

#include "../../src/sc55player.c"

#include <stdio.h>
#include <stdarg.h>

#define KEY_A 40
#define KEY_B 52
#define PULL  256
#define LIMIT 4000000L

/* ---- what the player asks of the core ------------------------------ */

char *I_FindFile(const char *wfname, const char *ext)
{ (void)wfname; (void)ext; return NULL; }
int I_SearchDir(int index, char *out, size_t len)
{ (void)index; (void)out; (void)len; return 0; }
void doom_printf(const char *fmt, ...) { (void)fmt; }
int lprintf(OutputLevels pri, const char *fmt, ...) { (void)pri; (void)fmt; return 0; }
int64_t filestream_read_file(const char *path, void **buf, int64_t *len)
{ (void)path; (void)buf; (void)len; return 0; }
int64_t path_get_size(const char *path) { (void)path; return -1; }
struct RDIR *retro_opendir(const char *name) { (void)name; return NULL; }
int retro_readdir(struct RDIR *rdir) { (void)rdir; return 0; }
bool retro_dirent_error(struct RDIR *rdir) { (void)rdir; return true; }
const char *retro_dirent_get_name(struct RDIR *rdir) { (void)rdir; return ""; }
bool retro_dirent_is_dir(struct RDIR *rdir, const char *unused)
{ (void)rdir; (void)unused; return false; }
void retro_closedir(struct RDIR *rdir) { (void)rdir; }

/* ---- the stand-in unit --------------------------------------------- */

static sp_int_t f_progs;        /* program changes seen */
static sp_int_t f_key;          /* the last note on */
static sp_int_t f_run_at_note;  /* channels 0.. reset in order before it */
static sp_int_t f_hold;         /* main: hold the worker in run() */
static sp_int_t f_held;         /* worker: it is held */
static int      f_status;       /* worker only: a parser */
static int      f_have;
static int      f_run;
#ifdef SC55_THREADED
static retro_eventcount_t f_gate;
#endif

static void *fake_find(void) { return &f_status; }
static void  fake_destroy(void *dev) { (void)dev; }
static uint32_t fake_voices(const void *dev) { (void)dev; return 1; }
static unsigned fake_rate(const void *dev) { (void)dev; return 44100; }

static void fake_midi(void *dev, const unsigned char *data, size_t len)
{
   size_t i;
   (void)dev;
   for (i = 0; i < len; i++)
   {
      unsigned char b = data[i];
      if (b & 0x80)
      {
         f_status = b;
         f_have   = 0;
         if ((b & 0xf0) == 0xc0)
         {
            int ch = b & 15;
            f_run  = (ch == 0) ? 1 : (ch == f_run ? f_run + 1 : 0);
            SP_STORE_INT(&f_progs, SP_LOAD_INT(&f_progs) + 1);
         }
         continue;
      }
      if (f_status == 0x90 && ++f_have == 1)
      {
         SP_STORE_INT(&f_run_at_note, f_run);
         SP_STORE_INT(&f_key, b);
      }
      else if (f_status == 0x90 && f_have == 2)
         f_have = 0;
   }
}

static size_t fake_run(void *dev, int32_t *frames, size_t count)
{
   (void)dev;
#ifdef SC55_THREADED
   while (SP_LOAD_INT(&f_hold))
   {
      int key;
      SP_STORE_INT(&f_held, 1);
      key = retro_eventcount_prepare_wait(&f_gate);
      if (!SP_LOAD_INT(&f_hold))
      {
         retro_eventcount_cancel_wait(&f_gate);
         break;
      }
      retro_eventcount_commit_wait(&f_gate, key);
   }
   SP_STORE_INT(&f_held, 0);
#endif
   memset(frames, 0, count * 2 * sizeof(*frames));
   return count;
}

static const sp_unit_t fake_unit =
{
   "fake", "fake", fake_find, fake_destroy, fake_midi, fake_voices,
   fake_rate, fake_run, 1.0f / 32768.0f, 1
};

/* ---- the songs ------------------------------------------------------ */

static unsigned char song_a[64], song_b[64];

static unsigned make_song(unsigned char *d, int key)
{
   static const unsigned char head[] =
   {
      'M','T','h','d', 0,0,0,6, 0,0, 0,1, 0,96,
      'M','T','r','k', 0,0,0,13
   };
   unsigned n = sizeof(head);
   memcpy(d, head, n);
   d[n++] = 0;    d[n++] = 0x90; d[n++] = (unsigned char)key; d[n++] = 64;
   d[n++] = 0x87; d[n++] = 0x68; d[n++] = 0x80; d[n++] = (unsigned char)key;
   d[n++] = 0;
   d[n++] = 0;    d[n++] = 0xff; d[n++] = 0x2f; d[n++] = 0;
   return n;
}

static const void *cur;

static void start(const unsigned char *song, unsigned len)
{
   if (cur)
   {
      sp_stop();
      sp_unregistersong(cur);
   }
   cur = sp_registersong(song, len);
   if (cur)
      sp_play(cur, 1);
}

static void yield(void)
{
#ifdef SC55_THREADED
   sthread_yield();
#endif
}

/* Render until the unit has been sent `key`; 0 if it never is. */
static int render_until_key(int key)
{
   static float buf[PULL * 2];
   long i;
   for (i = 0; i < LIMIT; i++)
   {
      sp_render_float(buf, PULL);
      if (SP_LOAD_INT(&f_key) == key)
         return 1;
      yield();
   }
   return 0;
}

static int fail(const char *what, int got, int want)
{
   printf("FAIL: %s: %d, expected %d\n", what, got, want);
   return 1;
}

int main(void)
{
   unsigned len_a = make_song(song_a, KEY_A);
   unsigned len_b = make_song(song_b, KEY_B);
   int      i, progs;

#ifdef SC55_THREADED
   if (!retro_eventcount_init(&f_gate))
      return fail("eventcount", 0, 1);
#endif
   sp_select(&fake_unit);
   sp_init(44100);
   sp_setvolume(15);

   start(song_a, len_a);
   if (!cur)
      return fail("song A registered", 0, 1);
   if (!render_until_key(KEY_A))
      return fail("song A reached the unit", SP_LOAD_INT(&f_key), KEY_A);
   if (SP_LOAD_INT(&f_progs) != 16 || SP_LOAD_INT(&f_run_at_note) != 16)
      return fail("song A's channel reset", SP_LOAD_INT(&f_progs), 16);

#ifdef SC55_THREADED
   {
      /* Hold the worker inside the unit, change the song, let it go. */
      static float buf[PULL * 2];
      long n;
      SP_STORE_INT(&f_hold, 1);
      for (n = 0; n < LIMIT && !SP_LOAD_INT(&f_held); n++)
      {
         sp_render_float(buf, PULL);
         yield();
      }
      if (!SP_LOAD_INT(&f_held))
         return fail("worker held", 0, 1);
      start(song_b, len_b);
      sp_render_float(buf, PULL);
      if (!SP_LOAD_INT(&f_held))
         return fail("worker still held after the song change", 0, 1);
      SP_STORE_INT(&f_hold, 0);
      retro_eventcount_notify(&f_gate);
   }
#else
   start(song_b, len_b);
#endif
   if (!render_until_key(KEY_B))
      return fail("song B reached the unit", SP_LOAD_INT(&f_key), KEY_B);
   if (SP_LOAD_INT(&f_progs) != 32)
      return fail("program changes after song B", SP_LOAD_INT(&f_progs), 32);
   if (SP_LOAD_INT(&f_run_at_note) != 16)
      return fail("song B's channel reset", SP_LOAD_INT(&f_run_at_note), 16);

   /* A burst of changes: only the last song has to arrive, whole. */
   for (i = 0; i < 400; i++)
   {
      static float buf[PULL * 2];
      start((i & 1) ? song_b : song_a, (i & 1) ? len_b : len_a);
      if (i % 3 == 0)
         sp_render_float(buf, PULL);
   }
   start(song_a, len_a);
   progs = SP_LOAD_INT(&f_progs);
   if (!render_until_key(KEY_A))
      return fail("the last song reached the unit", SP_LOAD_INT(&f_key), KEY_A);
   if (SP_LOAD_INT(&f_run_at_note) != 16)
      return fail("the last song's channel reset", SP_LOAD_INT(&f_run_at_note), 16);
   if (SP_LOAD_INT(&f_progs) < progs)
      return fail("program changes", SP_LOAD_INT(&f_progs), progs);

   sp_stop();
   sp_unregistersong(cur);
   sp_shutdown();
#ifdef SC55_THREADED
   retro_eventcount_free(&f_gate);
#endif
   printf("ok: %d program changes\n", SP_LOAD_INT(&f_progs));
   return 0;
}
