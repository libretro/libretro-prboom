/* maxwell.h: runs the Switch GPU's shader code, sixteen vertices or
 * pixels at a time.  Only the instructions src/hw/dksh has: another is an
 * error, to be added here with the encoding uam gives it
 * (nv50_ir_emit_gm107.cpp). */
#ifndef DK_MAXWELL_H
#define DK_MAXWELL_H

#include <stddef.h>
#include <stdint.h>

#define MX_LANES 16
#define MX_CBUFS 18
#define MX_ATTRS 256            /* a[]: words */

typedef union mx_reg
{
   float f[MX_LANES];
   uint32_t u[MX_LANES];
   int32_t i[MX_LANES];
} mx_reg_t;

typedef struct mx_prog mx_prog_t;

typedef struct mx_env
{
   const unsigned char *cb[MX_CBUFS];
   uint32_t cb_size[MX_CBUFS];
   /* texel for each lane in `mask`; `tex` counts from the stage's first binding */
   void (*sample)(void *user, unsigned tex, unsigned mask,
         const float *u, const float *v, mx_reg_t rgba[4]);
   void *user;
   const mx_reg_t *in;          /* MX_ATTRS; a fragment's are over w already */
   mx_reg_t *out;               /* a vertex's */
} mx_env_t;

/* `sph`: the header, with the code after it.  NULL, and why, on code it
 * does not know. */
mx_prog_t *mx_load(const unsigned char *sph, size_t size, int fragment, const char **why);
void mx_free(mx_prog_t *p);
/* the words of a[] it reads, into `used`: how many */
unsigned mx_inputs(const mx_prog_t *p, unsigned short used[MX_ATTRS]);
/* The lanes of `mask` that were not killed.  A fragment leaves its colour
 * in `color`.  *why is set when the code did what cannot be followed. */
unsigned mx_run(const mx_prog_t *p, const mx_env_t *env, unsigned mask,
      mx_reg_t color[4], const char **why);

#endif
