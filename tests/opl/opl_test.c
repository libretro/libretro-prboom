/* opl_test.c: the music chip's two-operator channels, which are made a
 * stretch of steady volume at a time, three channels' first operators side by
 * side (Channel__Blocks2), against the
 * template that makes them a sample at a time: the same samples, and the
 * same chip after them, whatever is in its registers.
 *
 * src/dbopl.c is included, for what is static there. */
#include <stdio.h>
#include <string.h>

#include "dbopl.c"

static Channel *by_sample_am(Channel *self, Chip *chip, Bit32u samples, Bit32s *output)
{
   return Channel__BlockTemplate(self, chip, samples, output, sm2AM);
}

static Channel *by_sample_fm(Channel *self, Chip *chip, Bit32u samples, Bit32s *output)
{
   return Channel__BlockTemplate(self, chip, samples, output, sm2FM);
}

static uint32_t seed;
static unsigned rnd(unsigned n)
{
   seed = seed * 1103515245u + 12345u;
   return ((seed >> 16) & 0x7fff) % n;
}

static void start(Chip *chip)
{
   memset(chip, 0, sizeof(*chip));
   Chip__Chip(chip);
   Chip__Setup(chip, 49716);
   Chip__WriteReg(chip, 0x01, 0x20);
}

/* put back what the two differ in by design, so that the rest can be compared */
static void swap_handlers(Chip *chip, int by_sample)
{
   int i;
   for (i = 0; i < 9; i++)
   {
      SynthHandler *h = &chip->chan[i].synthHandler;
      if (by_sample)
         *h = *h == Channel__BlockTemplate_sm2AM ? by_sample_am
            : *h == Channel__BlockTemplate_sm2FM ? by_sample_fm : *h;
      else
         *h = *h == by_sample_am ? Channel__BlockTemplate_sm2AM
            : *h == by_sample_fm ? Channel__BlockTemplate_sm2FM : *h;
   }
}

int main(void)
{
   static const unsigned char regs[] = { 0x20, 0x40, 0x60, 0x80, 0xe0, 0xa0, 0xb0, 0xc0, 0xb0 };
   static Chip a, b;
   static Bit32s out_a[2048], out_b[2048];
   unsigned kind, round, heard = 0;

   DBOPL_InitTables();
   /* few writes, for envelopes that run their course; many, at once; and
    * slow rates, which is what most music has */
   for (kind = 0; kind < 3; kind++)
   {
      seed = 1 + kind;
      start(&a);
      start(&b);
      for (round = 0; round < 6000; round++)
      {
         unsigned n, i, writes = rnd(kind == 1 ? 40 : 5);
         while (writes--)
         {
            unsigned base = regs[rnd(sizeof(regs))];
            unsigned reg  = base + rnd(base >= 0xa0 && base <= 0xc0 ? 9 : 22);
            unsigned val  = rnd(256);
            if (base == 0x40)
               val &= 0x1f;
            if (kind == 2 && (base == 0x60 || base == 0x80))
               val &= 0x73;
            Chip__WriteReg(&a, reg, (Bit8u)val);
            Chip__WriteReg(&b, reg, (Bit8u)val);
         }
         n = 1 + rnd(round % 9 ? 200 : 2048);
         Chip__GenerateBlock2(&a, n, out_a);
         swap_handlers(&b, 1);
         Chip__GenerateBlock2(&b, n, out_b);
         swap_handlers(&b, 0);
         for (i = 0; i < n; i++)
         {
            heard += out_a[i] != 0;
            if (out_a[i] != out_b[i])
            {
               printf("FAILED: kind %u, round %u: sample %u of %u is %d, not %d\n",
                     kind, round, i, n, (int)out_a[i], (int)out_b[i]);
               return 1;
            }
         }
         if (memcmp(&a, &b, sizeof(a)))
         {
            printf("FAILED: kind %u, round %u: the chip is not left as it should be\n", kind, round);
            return 1;
         }
      }
   }
   if (heard < 100000)
   {
      printf("FAILED: %u samples heard, the test tests nothing\n", heard);
      return 1;
   }
   printf("opl: %u samples heard, the same made either way\n", heard);
   return 0;
}
