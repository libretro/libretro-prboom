/* A weapon a DECORATE lump makes, in a room a wad written here has.
 *
 * Each session is a process of its own, and fires once with the keyboard:
 *
 *   stock    no lump; the pistol
 *   fist     a fist whose Fire goes on under labels of its own, by "goto" and
 *            by running into the next, with a frame of no time between
 *   round    a fist whose Fire goes round in no time at all
 *   pistol   a pistol with other pictures, and a flash that ends "LightDone"
 *   mbf21    that pistol, in a wad that has a DEHACKED lump for MBF21 too
 *
 *   older    the same, with a state loaded that the one before it saved: as a
 *            build that made other weapons of the wad would have
 *
 *   none     one of the things the stock tables leave to a wad, which says
 *            that nothing is dropped, stands before the player and is shot
 *   drop     the same, and the wad does not say: that is nothing too
 *   within   an imp whose frame of attack is the one it chases in, so that its
 *            action sets the state it is of, for good
 *   kinds    an imp that chases with a weapon's action, and a pistol that
 *            fires with an imp's
 *   boss     a thing the patch adds, whose death ends the level by UMAPINFO,
 *            that has it as Deh_Actor_150
 *   other    the same, and UMAPINFO has that of another
 *
 * None may hang.  The gun has to look after the shot as before it, and not
 * during it; the pistol unlike the stock one; and with the DEHACKED lump the
 * weapon is what that says, here the stock one, in that state too. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <unistd.h>
#include <signal.h>
#include <dlfcn.h>
#include <sys/wait.h>
#include <libretro.h>

#define FRAMES     620
#define KEY_AT     330          /* the fist's key; the game is begun by here */
#define FIRE_AT    450
#define BEFORE     (FIRE_AT - 2)
#define DURING     (FIRE_AT + 14)
#define AFTER      (FRAMES - 2)
#define STATE_AT   400
#define TOO_LONG   100          /* seconds, for a session of three or so */

enum { STOCK, FIST, ROUND, PISTOL, MBF21, OLDER, NONE, DROP, WITHIN, KINDS, BOSS, OTHER, SESSIONS };

static int      mode;
static int      frame_no;
static uint32_t out[3];         /* the gun: before, during and after */
static enum retro_pixel_format pix_fmt = RETRO_PIXEL_FORMAT_RGB565;
static char     sysdir[PATH_MAX];

static void log_cb(enum retro_log_level l, const char *f, ...) { (void)l; (void)f; }

static void video_refresh(const void *data, unsigned w, unsigned h, size_t pitch)
{
   const unsigned char *p = (const unsigned char*)data;
   unsigned bpp = pix_fmt == RETRO_PIXEL_FORMAT_XRGB8888 ? 4 : 2;
   uint32_t hash = 2166136261u;
   unsigned x, y;
   if (!p || (frame_no != BEFORE && frame_no != DURING && frame_no != AFTER))
      return;
   /* all of the view with a target in it; else over the status bar and
    * under the hole the shot leaves in the wall */
   for (y = mode >= NONE ? 0 : h * 108 / 200; y < h * 166 / 200; y++)
      for (x = w * 5 / 16 * bpp; x < w * 11 / 16 * bpp; x++)
         hash = (hash ^ p[y * pitch + x]) * 16777619u;
   out[frame_no == BEFORE ? 0 : frame_no == DURING ? 1 : 2] = hash;
}

static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *d, size_t f) { (void)d; return f; }
static void input_poll(void) { }

static int down(int from, int len)
{
   return frame_no >= from && frame_no < from + len;
}

static int16_t input_state(unsigned p, unsigned d, unsigned i, unsigned id)
{
   (void)i;
   if (p)
      return 0;
   if (d == RETRO_DEVICE_KEYBOARD)
   {
      /* the menu, then New Game, the episode and the skill */
      if (id == RETROK_ESCAPE)
         return down(100, 4);
      if (id == RETROK_RETURN)
         return down(140, 4) || down(180, 4) || down(220, 4) || down(260, 4);
      if (id == RETROK_1)
         return (mode == FIST || mode == ROUND) && down(KEY_AT, 4);
      if (id == RETROK_LCTRL || id == RETROK_RCTRL)
         return down(FIRE_AT, 4);
   }
   return 0;
}

static bool environ_cb(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = log_cb;
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
         pix_fmt = *(const enum retro_pixel_format*)data;
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char**)data = sysdir;
         return true;
      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool*)data = true;
         return true;
      case RETRO_ENVIRONMENT_GET_VARIABLE:
         ((struct retro_variable*)data)->value = NULL;
         return false;
      case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
         *(bool*)data = false;
         return true;
      default:
         break;
   }
   return false;
}

#define LUMPS 14

static void put16(unsigned char *p, unsigned v)
{
   p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8);
}

static void put32(unsigned char *p, uint32_t v)
{
   put16(p, v & 0xffffu); put16(p + 2, v >> 16);
}

static const char fist[] =
   "Actor TestFist : Weapon replaces Fist\n{\n States\n {\n"
   " Ready:\n  PUNG A 1 A_WeaponReady\n  loop\n"
   " Deselect:\n  PUNG A 1 A_Lower\n  loop\n"
   " Select:\n  PUNG A 1 A_Raise\n  loop\n"
   " Fire:\n  PUNG B 4\n"
   "  TNT1 A 0 A_JumpIfInventory(\"PowerStrength\", 1, \"Hard\")\n  goto Soft\n"
   " Soft:\n  PUNG C 4 A_CustomPunch(2, True, 0, \"BulletPuff\", 72)\n  goto Done\n"
   " Hard:\n  PUNG C 4 A_CustomPunch(20, True, 0, \"BulletPuff\", 72)\n"
   " Done:\n  PUNG D 5\n  PUNG C 4\n  PUNG B 5 A_ReFire\n  goto Ready\n }\n}\n";
static const char round_[] =
   "Actor TestFist : Weapon replaces Fist\n{\n States\n {\n"
   " Ready:\n  PUNG A 1 A_WeaponReady\n  loop\n"
   " Deselect:\n  PUNG A 1 A_Lower\n  loop\n"
   " Select:\n  PUNG A 1 A_Raise\n  loop\n"
   " Fire:\n  PUNG B 4\n  goto Round\n"
   " Round:\n  PUNG C 0\n  PUNG D 0\n  loop\n }\n}\n";
static const char pistol[] =
   "Actor TestPistol : Weapon replaces Pistol\n{\n States\n {\n"
   " Ready:\n  SHTG A 1 A_WeaponReady\n  loop\n"
   " Deselect:\n  SHTG A 1 A_Lower\n  loop\n"
   " Select:\n  SHTG A 1 A_Raise\n  loop\n"
   " Fire:\n  SHTG B 3\n  SHTG B 0 A_GunFlash\n"
   "  SHTG B 8 A_FireBullets(5.6, 0, 1, 5, \"BulletPuff\")\n  goto Ready\n"
   " Flash:\n  SHTF A 4 Bright A_Light1\n  goto LightDone\n }\n}\n";
static const char dehacked[] =
   "Patch File for DeHackEd v3.0\nDoom version = 2021\nPatch format = 6\n";

#define TARGET \
   "Patch File for DeHackEd v3.0\nDoom version = 2021\nPatch format = 6\n\n" \
   "Thing 151 (Target)\nID # = 8001\nHit points = 1\nWidth = 1310720\n" \
   "Height = 3670016\nMass = 100\nBits = 6\nInitial frame = 886\n" \
   "Death frame = 457\n"
static const char target_none[] = TARGET "Dropped item = 0\n";
static const char target[] = TARGET;
#define IMP \
   "Patch File for DeHackEd v3.0\nDoom version = 2021\nPatch format = 6\n\n" \
   "Thing 12 (Imp)\nID # = 8001\nHit points = 20000\n"
static const char target_boss[] = TARGET
   "Dropped item = 0\n\n[CODEPTR]\nFRAME 459 = BossDeath\n";
static const char info_boss[] =
   "MAP E1M1\n{\n bossaction = Deh_Actor_150, 11, 0\n levelname = \"Boss\"\n}\n";
static const char info_other[] =
   "MAP E1M1\n{\n bossaction = Deh_Actor_151, 11, 0\n levelname = \"Boss\"\n}\n";
static const char imp_within[] = IMP
   "Close attack frame = 444\nFar attack frame = 444\n";
static const char imp_kinds[] = IMP
   "\n[CODEPTR]\nFRAME 444 = FirePlasma\nFRAME 446 = ReFire\nFRAME 13 = Chase\n"
   "FRAME 14 = ReFire\n\nWeapon 1 (Pistol)\nShooting frame = 14\n";

/* E1M1 as one square room, and what the session adds */
static int write_map(const char *path, int s)
{
   static const char *const names[LUMPS] = { "E1M1", "THINGS", "LINEDEFS",
      "SIDEDEFS", "VERTEXES", "SEGS", "SSECTORS", "NODES", "SECTORS",
      "REJECT", "BLOCKMAP", "DECORATE", "DEHACKED", "UMAPINFO" };
   /* clockwise, so that the lines face into the room */
   static const short vx[4][2] = { {0,0}, {0,256}, {256,256}, {256,0} };
   static unsigned char things[20], lines[4 * 14], sides[4 * 30], verts[16];
   static unsigned char nodes[128], sectors[26], reject[1];
   const unsigned char *data[LUMPS];
   size_t len[LUMPS];
   unsigned char hdr[12], ent[16];
   uint32_t pos = 12;
   int i, nlen = 0;
   FILE *f;
   const char *decorate = s == FIST ? fist : s == ROUND ? round_
                        : s == STOCK ? "" : pistol;
   const int lumps = s == STOCK ? LUMPS - 3 : s >= BOSS ? LUMPS
                        : s >= MBF21 ? LUMPS - 1 : LUMPS - 2;
   const char *info = s == BOSS ? info_boss : info_other;

   const char *patch = s == NONE ? target_none : s == DROP ? target
      : s == WITHIN ? imp_within : s == KINDS ? imp_kinds
      : s >= BOSS ? target_boss : dehacked;

   put16(things, 160); put16(things + 2, 96);
   put16(things + 4, 90); put16(things + 6, 1); put16(things + 8, 7);
   put16(things + 10, 160); put16(things + 12, 200);
   put16(things + 14, 270); put16(things + 16, 8001); put16(things + 18, 7);
   for (i = 0; i < 4; i++)
   {
      put16(verts + i * 4, (unsigned)vx[i][0]);
      put16(verts + i * 4 + 2, (unsigned)vx[i][1]);
      put16(lines + i * 14, (unsigned)i);
      put16(lines + i * 14 + 2, (unsigned)((i + 1) & 3));
      put16(lines + i * 14 + 4, 1);
      put16(lines + i * 14 + 10, (unsigned)i);
      put16(lines + i * 14 + 12, 0xFFFF);
      sides[i * 30 + 4] = sides[i * 30 + 12] = '-';
      memcpy(sides + i * 30 + 20, "STARTAN2", 8);
   }
   put16(sectors, 0);
   put16(sectors + 2, 128);
   memcpy(sectors + 4, "FLOOR4_8", 8);
   memcpy(sectors + 12, "CEIL3_5", 7);
   put16(sectors + 20, 160);
   /* extended nodes: the room cut along its diagonal */
   memcpy(nodes, "XNOD", 4);            nlen = 4;
   put32(nodes + nlen, 4);              nlen += 4;
   put32(nodes + nlen, 0);              nlen += 4;
   put32(nodes + nlen, 2);              nlen += 4;
   put32(nodes + nlen, 2);              nlen += 4;
   put32(nodes + nlen, 2);              nlen += 4;
   put32(nodes + nlen, 4);              nlen += 4;
   for (i = 0; i < 4; i++)
   {
      put32(nodes + nlen, (uint32_t)i);             nlen += 4;
      put32(nodes + nlen, (uint32_t)((i + 1) & 3)); nlen += 4;
      put16(nodes + nlen, (unsigned)i);             nlen += 2;
      nodes[nlen++] = 0;
   }
   put32(nodes + nlen, 1);              nlen += 4;
   put16(nodes + nlen, 0);              nlen += 2;
   put16(nodes + nlen, 0);              nlen += 2;
   put16(nodes + nlen, 256);            nlen += 2;
   put16(nodes + nlen, 256);            nlen += 2;
   for (i = 0; i < 2; i++)
   {
      put16(nodes + nlen, 256);         nlen += 2;   /* top */
      put16(nodes + nlen, 0);           nlen += 2;   /* bottom */
      put16(nodes + nlen, 0);           nlen += 2;   /* left */
      put16(nodes + nlen, 256);         nlen += 2;   /* right */
   }
   /* right of the diagonal the last two lines, left of it the first */
   put32(nodes + nlen, 0x80000001UL);   nlen += 4;
   put32(nodes + nlen, 0x80000000UL);   nlen += 4;

   data[0] = hdr;      len[0] = 0;
   data[1] = things;   len[1] = s >= NONE ? 20 : 10;
   data[2] = lines;    len[2] = sizeof(lines);
   data[3] = sides;    len[3] = sizeof(sides);
   data[4] = verts;    len[4] = sizeof(verts);
   data[5] = hdr;      len[5] = 0;
   data[6] = hdr;      len[6] = 0;
   data[7] = nodes;    len[7] = (size_t)nlen;
   data[8] = sectors;  len[8] = sizeof(sectors);
   data[9] = reject;   len[9] = sizeof(reject);
   data[10] = hdr;     len[10] = 0;   /* the core makes the blockmap */
   data[11] = (const unsigned char*)decorate; len[11] = strlen(decorate);
   data[12] = (const unsigned char*)patch; len[12] = strlen(patch);
   data[13] = (const unsigned char*)info; len[13] = strlen(info);

   f = fopen(path, "wb");
   if (!f)
      return 0;
   for (i = 0; i < lumps; i++)
      pos += (uint32_t)len[i];
   memcpy(hdr, "PWAD", 4);
   put32(hdr + 4, (uint32_t)lumps);
   put32(hdr + 8, pos);
   fwrite(hdr, 1, 12, f);
   for (i = 0; i < lumps; i++)
      fwrite(data[i], 1, len[i], f);
   pos = 12;
   for (i = 0; i < lumps; i++)
   {
      memset(ent, 0, sizeof(ent));
      put32(ent, pos);
      put32(ent + 4, (uint32_t)len[i]);
      memcpy(ent + 8, names[i], strlen(names[i]));
      fwrite(ent, 1, 16, f);
      pos += (uint32_t)len[i];
   }
   return fclose(f) == 0;
}

#define SYM(h, n) do { \
   *(void**)(&n) = dlsym(h, #n); \
   if (!n) { fprintf(stderr, "missing %s\n", #n); return 2; } \
} while (0)

static int run_session(const char *core, const char *path, int fd)
{
   void *h;
   struct retro_game_info info;
   void (*retro_init)(void);
   void (*retro_deinit)(void);
   void (*retro_run)(void);
   size_t (*retro_serialize_size)(void);
   bool (*retro_serialize)(void*, size_t);
   bool (*retro_unserialize)(const void*, size_t);
   bool (*retro_load_game)(const struct retro_game_info*);
   void (*retro_unload_game)(void);
   void (*retro_set_controller_port_device)(unsigned, unsigned);
   void (*retro_set_environment)(retro_environment_t);
   void (*retro_set_video_refresh)(retro_video_refresh_t);
   void (*retro_set_audio_sample)(retro_audio_sample_t);
   void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
   void (*retro_set_input_poll)(retro_input_poll_t);
   void (*retro_set_input_state)(retro_input_state_t);

   h = dlopen(core, RTLD_NOW);
   if (!h) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
   SYM(h, retro_init);
   SYM(h, retro_deinit);
   SYM(h, retro_run);
   SYM(h, retro_serialize_size);
   SYM(h, retro_serialize);
   SYM(h, retro_unserialize);
   SYM(h, retro_load_game);
   SYM(h, retro_unload_game);
   SYM(h, retro_set_controller_port_device);
   SYM(h, retro_set_environment);
   SYM(h, retro_set_video_refresh);
   SYM(h, retro_set_audio_sample);
   SYM(h, retro_set_audio_sample_batch);
   SYM(h, retro_set_input_poll);
   SYM(h, retro_set_input_state);

   retro_set_environment(environ_cb);
   retro_set_video_refresh(video_refresh);
   retro_set_audio_sample(audio_sample);
   retro_set_audio_sample_batch(audio_batch);
   retro_set_input_poll(input_poll);
   retro_set_input_state(input_state);
   retro_init();
   memset(&info, 0, sizeof(info));
   info.path = path;
   if (!retro_load_game(&info))
   {
      fprintf(stderr, "retro_load_game failed for %s\n", path);
      return 2;
   }
   retro_set_controller_port_device(0, RETRO_DEVICE_KEYBOARD);
   for (frame_no = 0; frame_no < FRAMES; frame_no++)
   {
      if (frame_no == STATE_AT && (mode == PISTOL || mode == OLDER))
      {
         const size_t size = retro_serialize_size();
         void *state = malloc(size);
         FILE *f = fopen("decorate_weapon.state", mode == PISTOL ? "wb" : "rb");
         int ok = f && state;
         if (ok && mode == PISTOL)
            ok = retro_serialize(state, size) && fwrite(state, 1, size, f) == size;
         else if (ok)
         {
            const size_t got = fread(state, 1, size, f);
            ok = got && retro_unserialize(state, got);
         }
         if (f)
            fclose(f);
         free(state);
         if (!ok)
         {
            fprintf(stderr, "no state\n");
            return 2;
         }
      }
      retro_run();
   }
   retro_unload_game();
   retro_deinit();
   if (write(fd, out, sizeof(out)) != (ssize_t)sizeof(out))
      return 2;
   return 0;
}

int main(int argc, char **argv)
{
   static const char *const what[SESSIONS] = { "stock", "fist", "round", "pistol", "mbf21", "older", "none", "drop", "within", "kinds", "boss", "other" };
   uint32_t got[SESSIONS][3];
   char cwd[PATH_MAX], iwad[PATH_MAX], m3u[PATH_MAX + 32];
   FILE *f;
   int s, bad = 0;

   if (argc < 3)
   {
      fprintf(stderr, "usage: %s <core.so> <doom1 iwad>\n", argv[0]);
      return 2;
   }
   if (!realpath(".", cwd) || !realpath(argv[2], iwad))
      return 2;
   snprintf(sysdir, sizeof(sysdir), "%s", cwd);
   f = fopen("decorate_weapon.m3u", "w");
   if (!f)
      return 2;
   fprintf(f, "%s\ndecorate_weapon.wad\n", iwad);
   fclose(f);
   snprintf(m3u, sizeof(m3u), "%s/decorate_weapon.m3u", cwd);

   for (s = 0; s < SESSIONS; s++)
   {
      int fds[2], status;
      pid_t pid;
      if (!write_map("decorate_weapon.wad", s) || pipe(fds))
         return 2;
      pid = fork();
      if (pid < 0)
         return 2;
      if (!pid)
      {
         close(fds[0]);
         mode = s;
         alarm(TOO_LONG);
         _exit(run_session(argv[1], m3u, fds[1]));
      }
      close(fds[1]);
      if (read(fds[0], got[s], sizeof(got[s])) != (ssize_t)sizeof(got[s]))
      {
         waitpid(pid, &status, 0);
         printf("FAIL: %s %s\n", what[s], WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM
               ? "hung" : "gave no frames");
         bad = 1;
         close(fds[0]);
         continue;
      }
      close(fds[0]);
      waitpid(pid, &status, 0);
      if (!WIFEXITED(status) || WEXITSTATUS(status))
      {
         printf("FAIL: %s did not end cleanly\n", what[s]);
         return 1;
      }
      printf("%-6s before %08x during %08x after %08x\n", what[s],
            (unsigned)got[s][0], (unsigned)got[s][1], (unsigned)got[s][2]);
      if (s != ROUND && s < WITHIN && got[s][0] == got[s][1])
      {
         printf("FAIL: %s: no shot was fired\n", what[s]);
         bad = 1;
      }
      if (s != ROUND && s < NONE && got[s][0] != got[s][2])
      {
         printf("FAIL: %s: the gun is not back as it was\n", what[s]);
         bad = 1;
      }
   }
   if (bad)
      return 1;
   if (got[PISTOL][0] == got[STOCK][0])
   {
      printf("FAIL: DECORATE's pistol is not there\n");
      return 1;
   }
   if (memcmp(got[MBF21], got[STOCK], sizeof(got[STOCK])))
   {
      printf("FAIL: DECORATE has a weapon that DEHACKED is to have\n");
      return 1;
   }
   if (memcmp(got[OLDER], got[STOCK], sizeof(got[STOCK])))
   {
      printf("FAIL: the weapon is lost in a state of other weapons\n");
      return 1;
   }
   if (got[NONE][0] == got[NONE][2])
   {
      printf("FAIL: the target was not shot\n");
      return 1;
   }
   if (memcmp(got[DROP], got[NONE], sizeof(got[NONE])))
   {
      printf("FAIL: a wad's own thing drops what it does not name\n");
      return 1;
   }
   if (got[BOSS][2] == got[OTHER][2])
   {
      printf("FAIL: the level does not end with the boss that a patch added\n");
      return 1;
   }
   printf("decorate_weapon: they fire, and are ready again\n");
   return 0;
}
