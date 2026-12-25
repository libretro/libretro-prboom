/* disc_fuzz.c: src/w_disc.c by itself, on damaged images.
 *
 *   disc_fuzz <rounds> <file>...
 *
 * Each file is opened as it is, which has to find the game, and then
 * <rounds> times with bytes of what describes its contents changed, or
 * its end cut off.  What comes of that is either way: it must not read or
 * write past anything, which the sanitizers tell. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "doomtype.h"
#include "lprintf.h"
#include "w_disc.h"

int lprintf(OutputLevels pri, const char *fmt, ...)
{ (void)pri; (void)fmt; return 0; }

static unsigned long seed = 1;
static unsigned long rnd(void)
{
   seed = (seed * 1103515245ul + 12345ul) & 0xfffffffful;
   return seed >> 8;
}

int main(int argc, char **argv)
{
   int i, r, rounds = argc > 1 ? atoi(argv[1]) : 0, found = 0;

   for (i = 2; i < argc; i++)
   {
      const char *ext = strrchr(argv[i], '.');
      char path[64];
      unsigned char *d, *e;
      long n;
      FILE *f = fopen(argv[i], "rb");

      if (!f || !ext)
         return 2;
      fseek(f, 0, SEEK_END);
      n = ftell(f);
      rewind(f);
      d = (unsigned char *)malloc((size_t)n);
      e = (unsigned char *)malloc((size_t)n);
      if (!d || !e || fread(d, 1, (size_t)n, f) != (size_t)n)
         return 2;
      fclose(f);
      sprintf(path, "disc_fuzz_tmp%s", ext);
      for (r = 0; r <= rounds; r++)
      {
         long len = n, k, count = r ? 1 + (long)(rnd() % 6) : 0;

         memcpy(e, d, (size_t)n);
         for (k = 0; k < count; k++)
         {
            /* a ZIP says what it has at its end, a disc near its start */
            long span = n < 60000 ? n : 60000, at = (long)(rnd() % (unsigned long)span);
            if ((!strcmp(ext, ".zip") || !strcmp(ext, ".7z")) && (rnd() & 3))
               at = n - 1 - at % (n < 600 ? n : 600);
            e[at] = (rnd() & 1) ? (unsigned char)rnd()
                  : (unsigned char)(e[at] ^ (1u << (rnd() & 7)));
         }
         if (r && !(rnd() % 5))
            len = (long)(rnd() % (unsigned long)n);
         if (!(f = fopen(path, "wb")) || fwrite(e, 1, (size_t)len, f) != (size_t)len)
            return 2;
         fclose(f);
         W_IsDisc(path);
         if (W_OpenDisc(path, NULL, 0))
            found++;
         else if (!r)
         {
            printf("FAIL: no game in %s\n", argv[i]);
            return 1;
         }
         W_CloseDiscs();
      }
      remove(path);
      free(d);
      free(e);
   }
   printf("%d files, %d ways each: %d still had their game\n", argc - 2, rounds, found);
   return 0;
}
