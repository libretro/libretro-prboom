/* state_replay_test.c: a state that is loaded plays on exactly as the
 * run it was saved from did, and saves again as the same bytes.
 *
 *   state_replay_test <core.so> <iwad> [warm] [span] [sound|runahead|rollback]
 *
 * Runs <warm> frames, saves, runs <span> frames noting each frame's
 * picture and sound; loads the state, saves again, runs <span> frames
 * and compares.  Rewind, run-ahead and link play all rest on this.
 *
 * The picture, the sound and the bytes of the state after every frame
 * must match.  "runahead" and "rollback" do between the frames of the
 * second run what a frontend running ahead and one playing over a
 * network do.  STATE_REPLAY_WRITE=<path> writes the state after <warm>
 * frames there and stops: two processes, given memory filled in two
 * ways (MALLOC_PERTURB_), must write the same file.  Nor may a state
 * need more than retro_serialize_size() said when the game was loaded:
 * that is when a frontend makes its room for them.
 * STATE_REPLAY_KEEP=<path> writes the state and what the first run gave
 * there, and with STATE_REPLAY_FROM=<path> another process loads it from
 * there, having played nothing, and has to play on the same. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <dlfcn.h>
#include "libretro.h"

#define MAXSPAN 2048

static uint32_t vhash[2][MAXSPAN], ahash[2][MAXSPAN], shash[2][MAXSPAN];
static int pass = -1, at;
/* a frame run ahead of the one shown: not seen, not heard */
static int ahead;
static uint32_t acc_a;
static enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_0RGB1555;
static char sysdir[1024] = ".";

/* STATE_REPLAY_LOG=1 lets the core's log through */
static void log_cb(enum retro_log_level l, const char *f, ...)
{
   va_list ap;
   (void)l;
   if (!getenv("STATE_REPLAY_LOG"))
      return;
   va_start(ap, f);
   vfprintf(stderr, f, ap);
   va_end(ap);
}

static void video(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const unsigned char *p = (const unsigned char *)data;
   unsigned bpp = fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2, x, y;
   uint32_t hash = 2166136261u;
   if (pass < 0 || at >= MAXSPAN || ahead)
      return;
   if (p)
      for (y = 0; y < h; y++)
         for (x = 0; x < w * bpp; x++)
            hash = (hash ^ p[y * pitch + x]) * 16777619u;
   vhash[pass][at] = hash;
   /* STATE_REPLAY_DUMP=n writes frame n of each pass, to look at */
   if (p && getenv("STATE_REPLAY_DUMP") && at == atoi(getenv("STATE_REPLAY_DUMP")))
   {
      char name[64];
      FILE *f;
      sprintf(name, "replay_pass%d.ppm", pass);
      f = fopen(name, "wb");
      if (f)
      {
         fprintf(f, "P6\n%u %u\n255\n", w, h);
         for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
            {
               unsigned char rgb[3];
               if (bpp == 4)
               {
                  const unsigned char *q = p + y * pitch + x * 4;
                  rgb[0] = q[2]; rgb[1] = q[1]; rgb[2] = q[0];
               }
               else
               {
                  unsigned v = p[y * pitch + x * 2] | (p[y * pitch + x * 2 + 1] << 8);
                  rgb[0] = (unsigned char)((v >> 11) << 3);
                  rgb[1] = (unsigned char)(((v >> 5) & 63) << 2);
                  rgb[2] = (unsigned char)((v & 31) << 3);
               }
               fwrite(rgb, 1, 3, f);
            }
         fclose(f);
      }
   }
}

/* STATE_REPLAY_AUDIO=1 writes each pass's sound to replay_pass<n>.raw */
static FILE *audio_out;
static size_t audio_batch(const int16_t *d, size_t frames)
{
   size_t i;
   if (ahead)
      return frames;
   if (audio_out)
      fwrite(d, 4, frames, audio_out);
   for (i = 0; i < frames * 2; i++)
      acc_a = (acc_a ^ (uint16_t)d[i]) * 16777619u;
   return frames;
}
static void audio_sample(int16_t l, int16_t r) { int16_t s[2]; s[0] = l; s[1] = r; audio_batch(s, 1); }
static void input_poll(void) { }

/* STATE_REPLAY_PLAY=1: a game is started from the menu and played by
 * hand in a room written here.  The player presses the switch on the
 * wall ahead, which comes back out a second later, then looks about by
 * an amount that differs from frame to frame, so that anything the
 * core keeps between frames and leaves out of its state shows. */
#define PLAY_USE  240
#define PLAY_TURN 330
/* STATE_REPLAY_PLAY=4: the switch ends the level, and these go on past the
 * intermission, into the next one, and leave that one alone.
 * STATE_REPLAY_PLAY=5: with a text to read between the two, and a next one
 * written here.  Both have wall textures for floors, the other way about. */
#define PLAY_ON   330
static int playing, leaving, now;
static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{
   static const struct { int at; unsigned id; } keys[] = {
      { 30, RETRO_DEVICE_ID_JOYPAD_START }, { 50, RETRO_DEVICE_ID_JOYPAD_Y },
      { 70, RETRO_DEVICE_ID_JOYPAD_Y },     { 90, RETRO_DEVICE_ID_JOYPAD_Y },
      { PLAY_USE, RETRO_DEVICE_ID_JOYPAD_Y } };
   unsigned k;

   if (!playing || p)
      return 0;
   if (d == RETRO_DEVICE_JOYPAD)
   {
      for (k = 0; k < sizeof(keys) / sizeof(keys[0]); k++)
         if (id == keys[k].id && now >= keys[k].at && now < keys[k].at + 3)
            return 1;
      if (leaving && id == RETRO_DEVICE_ID_JOYPAD_Y && now >= PLAY_ON
            && (now < PLAY_ON + 120 || (leaving == 2 && now > PLAY_ON + 210
                  && now < PLAY_ON + 330)) && (now - PLAY_ON) % 30 < 3)
         return 1;
   }
   else if (d == RETRO_DEVICE_ANALOG && i == RETRO_DEVICE_INDEX_ANALOG_RIGHT
         && id == RETRO_DEVICE_ID_ANALOG_X && now >= PLAY_TURN)
      return (int16_t)(((now * 7919) % 17 - 6) * 2500);
   return 0;
}

/* what the states are for, as the frontend that makes them would say */
static int context;

static bool environ_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         /* STATE_REPLAY_NOLOG=1: a frontend that has none */
         if (getenv("STATE_REPLAY_NOLOG"))
            return false;
         ((struct retro_log_callback *)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         fmt = *(const enum retro_pixel_format *)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char **)data = sysdir;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
         if (data)
            *(int *)data = context;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool *)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
      {
         /* STATE_REPLAY_OPT="key=value,key=value" sets core options */
         struct retro_variable *var = (struct retro_variable *)data;
         const char *opt = getenv("STATE_REPLAY_OPT");
         static char val[8][64];
         static int  slot;
         size_t klen = var->key ? strlen(var->key) : 0;

         var->value = NULL;
         while (opt && klen)
         {
            if (!strncmp(opt, var->key, klen) && opt[klen] == '=')
            {
               size_t n = strcspn(opt + klen + 1, ",");
               char *out = val[slot++ & 7];
               if (n > 63)
                  n = 63;
               memcpy(out, opt + klen + 1, n);
               out[n] = 0;
               var->value = out;
               return true;
            }
            opt = strchr(opt, ',');
            if (opt)
               opt++;
         }
         return false;
      }
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool *)data = false;
         return true;
      default:
         break;
   }
   return false;
}

#define SYM(h, name) do { *(void **)&name = dlsym(h, #name); \
   if (!name) { printf("FAIL: no %s\n", #name); return 2; } } while (0)


/* STATE_REPLAY_MOD=1: a WAD whose every song is one small four-channel
 * module, written here, so that a player which can only seek is run
 * without a file of its own in the tree. */
static void put32(FILE *o, unsigned long v)
{
   fputc((int)(v & 255), o); fputc((int)((v >> 8) & 255), o);
   fputc((int)((v >> 16) & 255), o); fputc((int)((v >> 24) & 255), o);
}

static int write_mod_wad(const char *path)
{
   static const char *const more[] = {
      "D_INTRO", "D_INTROA", "D_INTER", "D_VICTOR", "D_BUNNY", "D_RUNNIN",
      "D_STALKS", "D_COUNTD", "D_BETWEE", "D_DOOM", "D_THE_DA", "D_SHAWN",
      "D_DDTBLU", "D_IN_CIT", "D_DEAD", "D_STLKS2", "D_THEDA2", "D_DOOM2",
      "D_DDTBL2", "D_RUNNI2", "D_DEAD2", "D_STLKS3", "D_ROMERO", "D_SHAWN2",
      "D_MESSAG", "D_COUNT2", "D_DDTBL3", "D_AMPIE", "D_THEDA3", "D_ADRIAN",
      "D_MESSG2", "D_ROMER2", "D_TENSE", "D_SHAWN3", "D_OPENIN", "D_EVIL",
      "D_ULTIMA", "D_READ_M", "D_DM2TTL", "D_DM2INT" };
   static const int periods[8] = { 428, 381, 339, 320, 285, 254, 226, 214 };
   static unsigned char mod[1084 + 2 * 1024 + 4096];
   char names[36 + 40][9];
   unsigned char *m = mod;
   int count = 0, e, l, i, pat, row, ch;
   unsigned long len;
   FILE *o;

   for (e = 1; e <= 4; e++)
      for (l = 1; l <= 9; l++)
         sprintf(names[count++], "D_E%dM%d", e, l);
   for (i = 0; i < (int)(sizeof(more) / sizeof(more[0])); i++)
      strcpy(names[count++], more[i]);

   memset(mod, 0, sizeof(mod));
   memcpy(m, "replay test", 11);
   m += 20;
   memcpy(m, "saw", 3);                 /* the one sample: 4096 bytes */
   m[22] = 0x08; m[23] = 0x00;          /* length in words, big-endian */
   m[25] = 64;                          /* volume */
   m[28] = 0x08; m[29] = 0x00;          /* it loops over its whole length */
   m += 30;
   for (i = 1; i < 31; i++, m += 30)
      m[29] = 1;
   *m++ = 4;                            /* four positions */
   *m++ = 127;
   m[1] = 1; m[3] = 1;                  /* patterns 0 1 0 1 */
   m += 128;
   memcpy(m, "M.K.", 4);
   m += 4;
   for (pat = 0; pat < 2; pat++)
      for (row = 0; row < 64; row++)
         for (ch = 0; ch < 4; ch++, m += 4)
            if (row % 4 == ch && (row / 4 + pat) % 2 == 0)
            {
               int per = periods[(row / 2 + ch * 2 + pat * 3) % 8];
               m[0] = (unsigned char)((per >> 8) & 15);
               m[1] = (unsigned char)(per & 255);
               m[2] = 0x10;
            }
   for (i = 0; i < 4096; i++)
      m[i] = (unsigned char)(int)(60.0 * ((i % 64) / 32.0 - 1.0));
   len = (unsigned long)(m + 4096 - mod);

   if (!(o = fopen(path, "wb")))
      return 0;
   fwrite("PWAD", 1, 4, o);
   put32(o, (unsigned long)count);
   put32(o, 12 + len);
   fwrite(mod, 1, len, o);
   for (i = 0; i < count; i++)
   {
      char name[8];
      memset(name, 0, sizeof(name));
      memcpy(name, names[i], strlen(names[i]));
      put32(o, 12);
      put32(o, len);
      fwrite(name, 1, 8, o);
   }
   fclose(o);
   return 1;
}

static void put16(unsigned char *p, int v)
{
   p[0] = (unsigned char)(v & 255);
   p[1] = (unsigned char)((v >> 8) & 255);
}

/* The room: one subsector, the player looking north at a wall that is a
 * switch to be pressed again and again (its light).  Its first vertex is
 * the only one as far east, and it has no blockmap: the one made for it
 * has to reach that far. */
static int write_room_wad(const char *path)
{
   static const short vx[4][2] = { { 400, 256 }, { 256, 0 }, { 0, 0 }, { 0, 256 } };
   static const int angle[4] = { 0xAB1F, 0x8000, 0x4000, 0 };
   static const char *const names[12] = { "E1M1", "THINGS", "LINEDEFS",
      "SIDEDEFS", "VERTEXES", "SEGS", "SSECTORS", "NODES", "SECTORS",
      "REJECT", "BLOCKMAP", "UMAPINFO" };
   /* what a map entry owns is to be given back with it */
   static const char plain[] =
      "map E1M1 { levelname = \"Room\" bossaction = BaronOfHell, 23, 666 }\n";
   static const char told[] =
      "map E1M1 { levelname = \"Room\" intertext = \"The room is behind you.\", "
      "\"Another one is ahead.\" interbackdrop = \"FLOOR4_8\" }\n";
   const char *info = atoi(getenv("STATE_REPLAY_PLAY")) == 5 ? told : plain;
   int m, maps = leaving == 2 ? 2 : 1;
   unsigned char things[10], lines[56], sides[120], verts[16], segs[48],
                 ssect[4], sector[26], reject[1];
   const unsigned char *data[12];
   unsigned long len[12], off = 12;
   FILE *o;
   int i;

   memset(things, 0, sizeof(things)); memset(lines, 0, sizeof(lines));
   memset(sides, 0, sizeof(sides));   memset(segs, 0, sizeof(segs));
   memset(sector, 0, sizeof(sector)); memset(reject, 0, sizeof(reject));
   put16(things, 128); put16(things + 2, 210); put16(things + 4, 90);
   /* STATE_REPLAY_PLAY=2: a start for the second player alone */
   put16(things + 6, leaving ? 1 : atoi(getenv("STATE_REPLAY_PLAY"))); put16(things + 8, 7);
   for (i = 0; i < 4; i++)
   {
      put16(verts + i * 4, vx[i][0]); put16(verts + i * 4 + 2, vx[i][1]);
      put16(lines + i * 14, i);       put16(lines + i * 14 + 2, (i + 1) & 3);
      put16(lines + i * 14 + 4, 1);   put16(lines + i * 14 + 10, i);
      put16(lines + i * 14 + 12, -1);
      sides[i * 30 + 4] = sides[i * 30 + 12] = '-';
      memcpy(sides + i * 30 + 20, i == 3 ? "SW1BRN1" : "STARTAN3", i == 3 ? 7 : 8);
      put16(segs + i * 12, i);        put16(segs + i * 12 + 2, (i + 1) & 3);
      put16(segs + i * 12 + 4, angle[i]); put16(segs + i * 12 + 6, i);
   }
   put16(lines + 3 * 14 + 6, leaving ? 11 /* S1: the exit */
                                     : 138 /* SR: the light turned on to 255 */);
   put16(lines + 3 * 14 + 8, 1);
   put16(ssect, 4); put16(ssect + 2, 0);
   put16(sector + 2, 128);
   memcpy(sector + 4, "FLOOR4_8", 8); memcpy(sector + 12, "CEIL3_5", 7);
   if (maps == 2)
   {
      memcpy(sector + 4, "STARTAN3", 8); memcpy(sector + 12, "SW1BRN1", 7);
   }
   put16(sector + 20, 192); put16(sector + 24, 1);

   memset(len, 0, sizeof(len));
   memset((void *)data, 0, sizeof(data));
   data[1] = things; len[1] = sizeof(things); data[2] = lines;  len[2] = sizeof(lines);
   data[3] = sides;  len[3] = sizeof(sides);  data[4] = verts;  len[4] = sizeof(verts);
   data[5] = segs;   len[5] = sizeof(segs);   data[6] = ssect;  len[6] = sizeof(ssect);
   data[8] = sector; len[8] = sizeof(sector); data[9] = reject; len[9] = sizeof(reject);
   data[11] = (const unsigned char *)info; len[11] = strlen(info);
   if (!(o = fopen(path, "wb")))
      return 0;
   for (i = 0; i < 12; i++)
      off += len[i] * (unsigned long)maps;
   fwrite("PWAD", 1, 4, o);
   put32(o, 12 * (unsigned long)maps);
   put32(o, off);
   for (m = 0; m < maps; m++)
   {
      if (m)
      {
         memset(sector + 4, 0, 16);
         memcpy(sector + 4, "SW1BRN1", 7); memcpy(sector + 12, "STARTAN3", 8);
         put16(lines + 3 * 14 + 6, 0);
      }
      for (i = 0; i < 12; i++)
         if (len[i])
            fwrite(data[i], 1, len[i], o);
   }
   for (off = 12, m = 0; m < maps; m++)
      for (i = 0; i < 12; off += len[i++])
      {
         char name[8];
         memset(name, 0, sizeof(name));
         memcpy(name, names[i], strlen(names[i]));
         if (!i)
            name[3] = (char)('1' + m);
         put32(o, off);
         put32(o, len[i]);
         fwrite(name, 1, 8, o);
      }
   fclose(o);
   return 1;
}

/* STATE_REPLAY_PLAY=3: the same room as a ZDoom map in text.  Its script
 * never ends.  It counts, and goes by what it has counted, so that one that
 * is not in the state, or has lost a number, shows: in the light, in what it
 * says, in where the pillar (a polyobject) is, and in a thing and a line
 * that are found by their ids and given it. */
static size_t zdoom_script(unsigned char *out)
{
   enum { TERMINATE = 1, PUSH = 3, LSPEC2 = 5, LSPEC4 = 7, ADD = 14, MUL = 16,
      MOD = 18, SETMAP = 26, MAP = 29, WORLD = 30, ADDMAP = 32, ADDWORLD = 33,
      GOTO = 52, DROP = 54, WAIT = 56, BEGIN = 85, END = 86, STRING = 87,
      NUMBER = 88, LINE = 99, THING = 180, SETARRAY = 227, ARRAY = 226,
      SAVE = 352 };
   static const int code[] = {
      PUSH, 3, ADDMAP, 0,
      /* a string of its own making, said */
      BEGIN, MAP, 0, NUMBER, SAVE, SETMAP, 1,
      BEGIN, MAP, 1, STRING, END,
      /* one array filled from 0 up, and far below it */
      MAP, 0, MAP, 0, SETARRAY, 2,
      PUSH, -1000000, MAP, 0, ADD, WORLD, 5, SETARRAY, 2,
      MAP, 0, PUSH, 3, MOD, SETARRAY, 3,
      PUSH, 0, ARRAY, 2, ADDWORLD, 5,
      PUSH, 3, ARRAY, 2, ADDWORLD, 5,
      MAP, 0, ADDWORLD, 5,
      /* Light_ChangeToValue(1, 96 + count * 5 % 128) */
      PUSH, 1, PUSH, 96, WORLD, 5, PUSH, 5, MUL, PUSH, 128, MOD, ADD, LSPEC2, 112,
      /* Polyobj_Move(1, 16, count * 24 % 256, 16) */
      PUSH, 1, PUSH, 16, MAP, 0, PUSH, 24, MUL, PUSH, 256, MOD, PUSH, 16, LSPEC4, 4,
      THING, LINE,                         /* filled in below */
      WAIT, 5,
      GOTO, 0 };
   size_t n = 8, i, k;

   memset(out, 0, 1024);
   memcpy(out, "ACS", 4);
   for (i = 0; i < sizeof(code) / sizeof(code[0]); i++)
   {
      int  w[16], count = 1;
      w[0] = code[i];
      if (i + 1 < sizeof(code) / sizeof(code[0]) && code[i] == THING && code[i + 1] == LINE)
      {
         /* SetThingSpecial(5, 0, count, 0...), SetLineSpecial(2, 0, count, 0...) */
         for (k = 0; k < 2; k++)
         {
            int j;
            const int w2[15] = { PUSH, k ? 2 : 5, PUSH, 0, MAP, 0, PUSH, 0, PUSH, 0,
                                 PUSH, 0, PUSH, 0, k ? LINE : THING };
            for (j = 0; j < 15; j++, n += 4)
            {
               put16(out + n, w2[j]);
               put16(out + n + 2, w2[j] >> 16);
            }
         }
         i++;
         continue;
      }
      if (i > 0 && code[i - 1] == GOTO)
         w[0] = 8;
      for (k = 0; k < (size_t)count; k++, n += 4)
      {
         put16(out + n, w[k]);
         put16(out + n + 2, w[k] >> 16);
      }
   }
   put16(out + 4, (int)n);                 /* the table: one script, OPEN */
   put16(out + n, 1);        n += 4;
   put16(out + n, 1001);     n += 4;
   put16(out + n, 8);        n += 4;
   n += 4;                                 /* it takes nothing */
   return n + 4;                           /* and there are no strings */
}

static int write_zdoom_wad(const char *path)
{
   static const short vx[8][2] = { { 400, 256 }, { 256, 0 }, { 0, 0 }, { 0, 256 },
                                   { 40, 130 }, { 40, 170 }, { 80, 170 }, { 80, 130 } };
   static const short things[4][4] = {     /* x, y, angle, type */
      { 128, 210, 90, 1 }, { 40, 130, 1, 9300 }, { 40, 130, 1, 9301 }, { 210, 200, 0, 2035 } };
   static const char *const names[5] = { "E1M1", "TEXTMAP", "ZNODES", "BEHAVIOR", "ENDMAP" };
   static char text[8192];
   unsigned char nodes[256], script[1024];
   const void *data[5];
   size_t len[5], off = 12, n = 0;
   FILE *o;
   int i;

   n += sprintf(text + n, "namespace = \"zdoom\";\n");
   for (i = 0; i < 4; i++)
      n += sprintf(text + n, "thing { x = %d.0; y = %d.0; angle = %d; type = %d; id = %d; "
            "skill1 = true; skill2 = true; skill3 = true; skill4 = true; skill5 = true; "
            "single = true; coop = true; dm = true; class1 = true; }\n",
            things[i][0], things[i][1], things[i][2], things[i][3], i == 3 ? 5 : 0);
   for (i = 0; i < 8; i++)
      n += sprintf(text + n, "vertex { x = %d.000; y = %d.0; }\n", vx[i][0], vx[i][1]);
   for (i = 0; i < 8; i++)
   {
      n += sprintf(text + n, "linedef { v1 = %d; v2 = %d; sidefront = %d; blocking = true; id = %d; ",
            i, (i & 4) | ((i + 1) & 3), i, i == 1 ? 2 : 0);
      if (i == 4)                          /* Polyobj_StartLine(1) */
         n += sprintf(text + n, "special = 1; arg0 = 1; ");
      n += sprintf(text + n, "}\nsidedef { sector = 0; texturemiddle = \"STARTAN3\"; }\n");
   }
   n += sprintf(text + n, "sector { heightceiling = 128; texturefloor = \"FLOOR4_8\"; "
         "textureceiling = \"CEIL3_5\"; lightlevel = 192; id = 1; }\n");
   data[1] = text;  len[1] = n;

   /* one subsector of the eight, and no node */
   memset(nodes, 0, sizeof(nodes));
   memcpy(nodes, "XNOD", 4);
   put16(nodes + 4, 8);  put16(nodes + 12, 1);
   put16(nodes + 16, 8); put16(nodes + 20, 8);
   for (i = 0, n = 24; i < 8; i++, n += 11)
   {
      put16(nodes + n, i);
      put16(nodes + n + 4, (i & 4) | ((i + 1) & 3));
      put16(nodes + n + 8, i);
   }
   data[2] = nodes; len[2] = n + 4;
   data[3] = script; len[3] = zdoom_script(script);
   data[0] = data[4] = NULL; len[0] = len[4] = 0;

   if (!(o = fopen(path, "wb")))
      return 0;
   for (i = 0; i < 5; i++)
      off += len[i];
   fwrite("PWAD", 1, 4, o);
   put32(o, 5);
   put32(o, off);
   for (i = 0; i < 5; i++)
      if (len[i])
         fwrite(data[i], 1, len[i], o);
   for (off = 12, i = 0; i < 5; off += len[i++])
   {
      char name[8];
      memset(name, 0, sizeof(name));
      memcpy(name, names[i], strlen(names[i]));
      put32(o, off);
      put32(o, len[i]);
      fwrite(name, 1, 8, o);
   }
   fclose(o);
   return 1;
}

/* the state now, in a block of its own; its size goes with the level */
static bool (*core_serialize)(void *, size_t);
static bool (*core_unserialize)(const void *, size_t);
static size_t (*core_size)(void);
static size_t size_loaded, grew;

#define KEPT 8
static unsigned char *kept[KEPT];
static size_t kept_size[KEPT], kept_cap[KEPT];

/* A state into memory that holds something else: what the core leaves
 * unwritten shows.  One made to run ahead is not cleared to its end, and what
 * it leaves there is cleared here, for the rest to compare. */
static bool save(void *buf, size_t size, int dirt)
{
   unsigned char *b = (unsigned char *)buf;
   memset(b, dirt, size);
   if (!core_serialize(b, size))
      return false;
   if (context == RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE)
      while (size && b[size - 1] == dirt)
         b[--size] = 0;
   return true;
}

static int keep(int k, uint32_t *hash)
{
   size_t i, n = core_size();
   uint32_t h = 2166136261u;

   if (n > kept_cap[k])
   {
      free(kept[k]);
      kept[k]     = (unsigned char *)malloc(n);
      kept_cap[k] = kept[k] ? n : 0;
   }
   kept_size[k] = n;
   if (n > size_loaded)
      grew = n;
   if (n > kept_cap[k])
      return 0;
   if (!save(kept[k], n, pass > 0 ? 0xA5 : 0x5A))
      return 0;
   for (i = 0; i + 4 <= n; i += 4)
   {
      uint32_t w;
      memcpy(&w, kept[k] + i, 4);
      h  = (h ^ w) * 16777619u;
      h ^= h >> 15;
   }
   *hash = h;
   return 1;
}

static int go_back(int k)
{
   return core_unserialize(kept[k], kept_size[k]);
}

int main(int argc, char **argv)
{
   FILE *from;
   void (*retro_set_environment)(retro_environment_t);
   void (*retro_set_video_refresh)(retro_video_refresh_t);
   void (*retro_set_audio_sample)(retro_audio_sample_t);
   void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*retro_set_input_poll)(retro_input_poll_t);
   void (*retro_set_input_state)(retro_input_state_t);
   void (*retro_init)(void);
   void (*retro_deinit)(void);
   bool (*retro_load_game)(const struct retro_game_info *);
   void (*retro_unload_game)(void);
   void (*retro_run)(void);
   size_t (*retro_serialize_size)(void);
   bool (*retro_serialize)(void *, size_t);
   bool (*retro_unserialize)(const void *, size_t);
   struct retro_game_info info;
   unsigned char *s1, *s2;
   size_t size, i;
   int warm = argc > 3 ? atoi(argv[3]) : 400, span = argc > 4 ? atoi(argv[4]) : 300;
   int f, bad_v = -1, bad_a = -1, bad_s = -1, back = 0, rc = 0;
   int rollback = argc > 5 && !strcmp(argv[5], "rollback");
   int runahead = argc > 5 && !strcmp(argv[5], "runahead");
   long first = -1, differ = 0;
   void *h;
   char *slash;

   context = runahead ? RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE
      : rollback ? RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY
      : RETRO_SAVESTATE_CONTEXT_NORMAL;

   if (argc < 3)
      return 2;
   if (span > MAXSPAN)
      span = MAXSPAN;
   h = dlopen(argv[1], RTLD_NOW);
   if (!h) { printf("FAIL: %s\n", dlerror()); return 2; }
   SYM(h, retro_set_environment); SYM(h, retro_set_video_refresh);
   SYM(h, retro_set_audio_sample); SYM(h, retro_set_audio_sample_batch);
   SYM(h, retro_set_input_poll); SYM(h, retro_set_input_state);
   SYM(h, retro_init); SYM(h, retro_deinit); SYM(h, retro_load_game);
   SYM(h, retro_unload_game); SYM(h, retro_run);
   SYM(h, retro_serialize_size); SYM(h, retro_serialize); SYM(h, retro_unserialize);

   core_serialize = retro_serialize; core_unserialize = retro_unserialize;
   core_size = retro_serialize_size;

   strncpy(sysdir, argv[2], sizeof(sysdir) - 1);
   slash = strrchr(sysdir, '/');
   if (slash) *slash = 0; else strcpy(sysdir, ".");

   retro_set_environment(environ_cb);
   retro_set_video_refresh(video);
   retro_set_audio_sample(audio_sample);
   retro_set_audio_sample_batch(audio_batch);
   retro_set_input_poll(input_poll);
   retro_set_input_state(input_state);
   retro_init();
   memset(&info, 0, sizeof(info));
   info.path = argv[2];
   /* STATE_REPLAY_CFG="music_volume 0;sfx_volume 15" runs the game from
    * a playlist with those lines as its config, in the working
    * directory; STATE_REPLAY_PWAD=<path> adds a WAD to the playlist */
   if (getenv("STATE_REPLAY_CFG") || getenv("STATE_REPLAY_PWAD")
         || getenv("STATE_REPLAY_MOD") || getenv("STATE_REPLAY_PLAY"))
   {
      static char list[4096 + 32];
      char cwd[4096], iwad[4096];
      const char *c = getenv("STATE_REPLAY_CFG");
      const char *w = getenv("STATE_REPLAY_PWAD");
      FILE *o;
      if (!c)
         c = "";
      if (getenv("STATE_REPLAY_MOD"))
      {
         if (!write_mod_wad("replay_mod.wad"))
            return 2;
         w = "replay_mod.wad";
      }
      if (getenv("STATE_REPLAY_PLAY"))
      {
         leaving = atoi(getenv("STATE_REPLAY_PLAY")) - 3;
         if (leaving < 0)
            leaving = 0;
         if (!(atoi(getenv("STATE_REPLAY_PLAY")) == 3 ? write_zdoom_wad("replay_room.wad")
                                                      : write_room_wad("replay_room.wad")))
            return 2;
         w       = "replay_room.wad";
         playing = 1;
      }
      if (!realpath(".", cwd) || !realpath(argv[2], iwad))
         return 2;
      if (!(o = fopen("replay_run.prboom.cfg", "w")))
         return 2;
      for (; *c; c++)
         fputc(*c == ';' ? '\n' : *c, o);
      fputc('\n', o);
      fclose(o);
      if (!(o = fopen("replay_run.m3u", "w")))
         return 2;
      fprintf(o, "%s\n", iwad);
      if (w)
      {
         char pwad[4096];
         if (!realpath(w, pwad))
            return 2;
         fprintf(o, "%s\n", pwad);
      }
      fclose(o);
      snprintf(list, sizeof(list), "%s/replay_run.m3u", cwd);
      info.path = list;
   }
   if (!retro_load_game(&info)) { printf("FAIL: load\n"); return 2; }
   if (playing)
   {
      /* the gamepad with two sticks: "Modern" */
      void (*retro_set_controller_port_device)(unsigned, unsigned);
      SYM(h, retro_set_controller_port_device);
      retro_set_controller_port_device(0, RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_ANALOG, 2));
   }

   size_loaded = retro_serialize_size();
   from = getenv("STATE_REPLAY_FROM") ? fopen(getenv("STATE_REPLAY_FROM"), "rb") : NULL;
   for (f = 0; f < (from ? 5 : warm); f++, now++)
      retro_run();
   size = retro_serialize_size();
   s1 = (unsigned char *)calloc(1, size);
   s2 = (unsigned char *)malloc(size);
   if (!size || !save(s1, size, 0x5A)) { printf("FAIL: save\n"); return 2; }
   if (getenv("STATE_REPLAY_WRITE"))
   {
      FILE *o = fopen(getenv("STATE_REPLAY_WRITE"), "wb");
      if (!o || fwrite(s1, 1, size, o) != size) { printf("FAIL: write\n"); return 2; }
      fclose(o);
      retro_unload_game();
      retro_deinit();
      free(s1); free(s2);
      return 0;
   }
   if (getenv("STATE_REPLAY_FROM"))
   {
      if (!from || fread(s1, 1, size, from) != size
            || fread(vhash[0], sizeof(vhash[0]), 1, from) != 1
            || fread(ahash[0], sizeof(ahash[0]), 1, from) != 1
            || fread(shash[0], sizeof(shash[0]), 1, from) != 1)
      {
         printf("FAIL: read\n");
         return 2;
      }
      fclose(from);
   }
   for (pass = from ? 1 : 0; pass < 2; pass++)
   {
      /* "runahead": the plain run starts from a load too, and one from
       * as far on as the other run's, so that the two differ by the
       * running ahead and nothing else; what a load alone does is the
       * "sound" runs' to hold */
      if (pass == 0 && (runahead || rollback))
      {
         ahead = 1;
         for (at = 0; at < span; at++, now++)
            retro_run();
         ahead = 0;
         now   = warm;
         if (!retro_unserialize(s1, size))
         {
            printf("FAIL: load state\n");
            return 2;
         }
      }
      if (pass == 1)
      {
         if (!retro_unserialize(s1, size)) { printf("FAIL: load state\n"); return 2; }
         if (!save(s2, size, 0xA5)) { printf("FAIL: save after load\n"); return 2; }
         /* a buffer may be at any address, and hold anything */
         {
            unsigned char *odd = (unsigned char *)malloc(size + 1);
            int same;
            same = save(odd + 1, size, 0x5A) && !memcmp(odd + 1, s2, size)
               && retro_unserialize(odd + 1, size);
            free(odd);
            if (!same) { printf("FAIL: at an odd address\n"); return 2; }
         }
      }
      if (getenv("STATE_REPLAY_AUDIO"))
      {
         char name[32];
         if (audio_out)
            fclose(audio_out);
         sprintf(name, "replay_pass%d.raw", pass);
         audio_out = fopen(name, "wb");
      }
      for (at = 0, now = warm; at < span; at++, now++)
      {
         acc_a = 2166136261u;
         retro_run();
         ahash[pass][at] = acc_a;
         /* "runahead": as a frontend running one frame ahead does, the
          * second pass saves after every frame, runs a frame nobody
          * sees or hears, and loads */
         if (pass == 1 && runahead)
         {
            if (!keep(0, &shash[pass][at])) { printf("FAIL: save\n"); return 2; }
            ahead = 1;
            retro_run();
            ahead = 0;
            if (!go_back(0)) { printf("FAIL: load state\n"); return 2; }
         }
         /* "rollback": the state is kept after every frame, and after
          * every eighth it is taken back seven and those are run again,
          * their states kept again: word has come of what another
          * player did.  Each has to be the state it was. */
         else if (pass == 1 && rollback)
         {
            int slot = at % 8;
            if (!keep(slot, &shash[pass][at])) { printf("FAIL: save\n"); return 2; }
            if (slot == 7)
            {
               int k, end = now;
               if (!go_back(0)) { printf("FAIL: load state\n"); return 2; }
               ahead = 1;
               for (k = 1; k < 8; k++)
               {
                  uint32_t h;
                  now = end - 7 + k;
                  retro_run();
                  if (!keep(k, &h)) { printf("FAIL: save\n"); return 2; }
                  if (h != shash[0][at - 7 + k])
                     back++;
               }
               ahead = 0;
            }
         }
         else if (!keep(0, &shash[pass][at])) { printf("FAIL: save\n"); return 2; }
         /* STATE_REPLAY_SNAP=n: where the state after frame n of the
          * second run differs from the first's */
         if (getenv("STATE_REPLAY_SNAP") && at == atoi(getenv("STATE_REPLAY_SNAP")))
         {
            static unsigned char *snap[2];
            static size_t snap_size;
            int    slot = pass == 1 && rollback ? at % 8 : 0;
            size_t zs = kept_size[slot], k, runs = 0;
            snap[pass] = (unsigned char *)malloc(zs);
            memcpy(snap[pass], kept[slot], zs);
            if (pass == 1 && zs != snap_size)
            {
               printf("  snap %d: %lu bytes -> %lu\n", at, (unsigned long)snap_size, (unsigned long)zs);
               if (zs > snap_size)
                  zs = snap_size;
            }
            snap_size = zs;
            if (pass == 1)
               for (k = 0; k < zs && runs < 40; k++)
                  if (snap[0][k] != snap[1][k])
                  {
                     size_t j = k;
                     while (j < zs && (snap[0][j] != snap[1][j] || (j + 8 < zs && memcmp(snap[0] + j, snap[1] + j, 8))))
                        j++;
                     printf("  snap %d: bytes %lu..%lu differ: %02x %02x -> %02x %02x (from %lu)\n", at, (unsigned long)k, (unsigned long)(j - 1),
                           snap[0][k & ~(size_t)1], snap[0][k | 1], snap[1][k & ~(size_t)1], snap[1][k | 1], (unsigned long)(k & ~(size_t)1));
                     runs++;
                     k = j;
                  }
         }
      }
   }
   if (getenv("STATE_REPLAY_KEEP"))
   {
      FILE *o = fopen(getenv("STATE_REPLAY_KEEP"), "wb");
      if (!o || fwrite(s1, 1, size, o) != size
            || fwrite(vhash[0], sizeof(vhash[0]), 1, o) != 1
            || fwrite(ahash[0], sizeof(ahash[0]), 1, o) != 1
            || fwrite(shash[0], sizeof(shash[0]), 1, o) != 1)
      {
         printf("FAIL: write\n");
         return 2;
      }
      fclose(o);
   }
   for (i = 0; i < size; i++)
      if (s1[i] != s2[i])
      {
         if (first < 0) first = (long)i;
         differ++;
      }
   /* where: the first few runs of bytes that differ */
   {
      int runs = 0;
      for (i = 0; i < size && runs < 12; i++)
         if (s1[i] != s2[i])
         {
            size_t j = i;
            while (j < size && (s1[j] != s2[j] || (j + 8 < size && memcmp(s1 + j, s2 + j, 8))))
               j++;
            printf("  bytes %lu..%lu differ", (unsigned long)i, (unsigned long)(j - 1));
            if (j - i <= 8)
            {
               size_t q;
               printf(":");
               for (q = i; q < j; q++) printf(" %02x", s1[q]);
               printf(" ->");
               for (q = i; q < j; q++) printf(" %02x", s2[q]);
            }
            printf("\n");
            runs++;
            i = j;
         }
   }
   {
      int nv = 0, na = 0, lv = -1, la = -1;
      for (f = 0; f < span; f++)
      {
         if (vhash[0][f] != vhash[1][f]) { if (bad_v < 0) bad_v = f; nv++; lv = f; }
         if (ahash[0][f] != ahash[1][f]) { if (bad_a < 0) bad_a = f; na++; la = f; }
         if (shash[0][f] != shash[1][f] && bad_s < 0) bad_s = f;
      }
      if (getenv("STATE_REPLAY_LIST"))
         for (f = 0; f < span; f++)
            if (vhash[0][f] != vhash[1][f])
            {
               int g, same = -1;
               /* is it another frame of the saved run, shown early or late? */
               for (g = f - 4; g <= f + 4; g++)
                  if (g >= 0 && g < span && vhash[0][g] == vhash[1][f])
                     same = g;
               if (same >= 0) printf("%d(=%d) ", f, same); else printf("%d ", f);
            }
      if (nv || na)
         printf("  picture: %d frames differ, the last %d; sound: %d, the last %d\n", nv, lv, na, la);
   }
   printf("state %lu bytes; saved again after a load: %ld differ", (unsigned long)size, differ);
   if (first >= 0) printf(" (first at %ld)", first);
   printf("\n%d frames after the load: picture ", span);
   if (bad_v < 0) printf("the same"); else printf("differs from frame %d", bad_v);
   printf(", sound ");
   if (bad_a < 0) printf("the same"); else printf("differs from frame %d", bad_a);
   printf(", state ");
   if (bad_s < 0) printf("the same\n"); else printf("differs from frame %d\n", bad_s);
   if (back)
      printf("%d frames run again gave another state\n", back);
   if (grew)
      printf("the state grew from %lu bytes to %lu\n",
            (unsigned long)size_loaded, (unsigned long)grew);
   if (bad_v >= 0 || bad_a >= 0 || bad_s >= 0 || differ || back || grew)
   {
      printf("FAIL\n");
      rc = 1;
   }
   else
      printf("state replay: ok\n");
   retro_unload_game();
   retro_deinit();
   free(s1); free(s2);
   for (f = 0; f < KEPT; f++)
      free(kept[f]);
   return rc;
}
