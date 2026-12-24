/* maxwell.c: see maxwell.h. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "maxwell.h"

#define SPH_SIZE 0x50
#define MAX_INS  1024
/* where a stage's textures lie in deko3d's own constants (driver_constbuf.h), in words */
#define TEX_BASE(fragment) (4u + ((fragment) ? 4u : 0u) * 104u)

enum
{
   OP_NOP, OP_MOV, OP_FADD, OP_FMUL, OP_FFMA, OP_FMNMX, OP_FSETP, OP_ISETP, OP_MUFU, OP_F2I,
   OP_IADD, OP_ISCADD, OP_SHL, OP_LOP, OP_LDC, OP_ALD, OP_AST, OP_IPA, OP_TEXS,
   OP_KIL, OP_EXIT, OP_BRA, OP_PBK, OP_BRK
};

/* where an operand is */
enum { AT_REG, AT_IMM, AT_CB };

typedef struct opnd
{
   unsigned char at, neg, abs;
   unsigned short n;            /* register, or constant buffer */
   uint32_t v;                  /* the value, or the offset into it */
} opnd_t;

typedef struct ins
{
   unsigned char op, pred, prednot, sat, sub, pdst, pand, pandnot;
   unsigned char dst, dst2;
   opnd_t a, b, c;
   int target;
   uint32_t off;
   unsigned tex, size;
} ins_t;

struct mx_prog
{
   unsigned n;
   int fragment;
   ins_t ins[MAX_INS];
   unsigned short used[MX_ATTRS];
   unsigned nused;
   unsigned nregs;              /* the highest register it names, and one more */
};

#define BITS(w, at, len) ((unsigned)(((w) >> (at)) & ((1ull << (len)) - 1)))

static opnd_t reg(uint64_t w, int at)
{
   opnd_t o;
   memset(&o, 0, sizeof(o));
   o.n = (unsigned short)BITS(w, at, 8);
   return o;
}

static opnd_t imm(uint32_t v)
{
   opnd_t o;
   memset(&o, 0, sizeof(o));
   o.at = AT_IMM;
   o.v  = v;
   return o;
}

/* the second operand's three forms: a register, 19 bits and a sign, a
 * constant */
static opnd_t second(uint64_t w, int flt)
{
   unsigned form = BITS(w, 60, 4);
   if (form == 5)
      return reg(w, 20);
   if (form == 3)
   {
      uint32_t v = BITS(w, 20, 19) | BITS(w, 56, 1) << 19;
      return imm(flt ? v << 12 : v | (v & 0x80000u ? 0xfff00000u : 0u));
   }
   {
      opnd_t o;
      memset(&o, 0, sizeof(o));
      o.at = AT_CB;
      o.n  = (unsigned short)BITS(w, 34, 5);
      o.v  = BITS(w, 20, 14) << 2;
      return o;
   }
}

static int decode(uint64_t w, ins_t *d, int at)
{
   uint32_t hi = (uint32_t)(w >> 32);
   /* the forms of one instruction, without the immediate's sign */
   unsigned form = hi >> 28, alu = (hi >> 19) & 0x1ff;
   int three = form == 5 || form == 4 || form == 3;

   memset(d, 0, sizeof(*d));
   d->pred    = (unsigned char)BITS(w, 16, 3);
   d->prednot = (unsigned char)BITS(w, 19, 1);
   d->dst     = (unsigned char)BITS(w, 0, 8);
   d->a       = reg(w, 8);

   switch (hi >> 20)
   {
      case 0x010:
         d->op = OP_MOV;
         d->b  = imm((uint32_t)(w >> 20));
         return BITS(w, 12, 4) == 15;
      case 0x508:
         d->op    = OP_MUFU;
         d->sub   = (unsigned char)BITS(w, 20, 4);
         d->a.neg = (unsigned char)BITS(w, 48, 1);
         d->a.abs = (unsigned char)BITS(w, 46, 1);
         d->sat   = (unsigned char)BITS(w, 50, 1);
         return d->sub == 4 || d->sub == 5 || d->sub == 8;
      case 0x50b:
         d->op = OP_NOP;
         return 1;
      case 0xe30: d->op = OP_EXIT; return BITS(w, 0, 5) == 15;
      case 0xe33: d->op = OP_KIL;  return BITS(w, 0, 5) == 15;
      case 0xe34: d->op = OP_BRK;  return BITS(w, 0, 5) == 15;
      case 0xe24:
      case 0xe2a:
      {
         int32_t rel = (int32_t)(BITS(w, 20, 24) << 8) >> 8;
         d->op     = hi >> 20 == 0xe24 ? OP_BRA : OP_PBK;
         d->target = at + 8 + rel;
         if (d->op == OP_PBK)
         {
            d->pred    = 7;       /* it has no predicate */
            d->prednot = 0;
         }
         return 1;
      }
      case 0xef9:
         d->op  = OP_LDC;
         d->b.n = (unsigned short)BITS(w, 36, 5);
         d->off = (uint32_t)((int32_t)(BITS(w, 20, 16) << 16) >> 16);
         return BITS(w, 48, 3) == 4 && BITS(w, 44, 2) == 0;
      case 0xefd:
      case 0xeff:
         d->op   = hi >> 20 == 0xefd ? OP_ALD : OP_AST;
         d->off  = BITS(w, 20, 10);
         d->size = BITS(w, 47, 2) + 1;
         return d->a.n == 255 && !BITS(w, 31, 1) && !BITS(w, 32, 1);
      default:
         break;
   }
   switch (hi >> 24)
   {
      case 0xe0:
         d->op  = OP_IPA;
         d->off = BITS(w, 28, 10);
         d->sub = (unsigned char)BITS(w, 54, 2);
         d->sat = (unsigned char)BITS(w, 51, 1);
         d->b   = reg(w, 20);
         return d->sub <= 1 && !BITS(w, 52, 2) && d->a.n == 255;
      case 0xd8:
         d->op   = OP_TEXS;
         d->sub  = (unsigned char)BITS(w, 50, 3);
         d->dst2 = (unsigned char)BITS(w, 28, 8);
         d->b    = reg(w, 20);
         d->tex  = BITS(w, 36, 13);
         return BITS(w, 53, 4) == 1 || BITS(w, 53, 4) == 2;      /* 2D, and at level zero */
      case 0x08: case 0x09: case 0x0a: case 0x0b:
         d->op    = OP_FADD;
         d->b     = imm((uint32_t)(w >> 20));
         d->b.abs = (unsigned char)BITS(w, 57, 1);
         d->a.neg = (unsigned char)BITS(w, 56, 1);
         d->a.abs = (unsigned char)BITS(w, 54, 1);
         d->b.neg = (unsigned char)BITS(w, 53, 1);
         return 1;
      default:
         break;
   }
   if (!three)
      return 0;
   if (form == 5 && (hi >> 23) == (0x51800000u >> 23))
   {
      d->op = OP_FFMA;
      d->b  = reg(w, 39);
      d->c.at = AT_CB;
      d->c.n  = (unsigned short)BITS(w, 34, 5);
      d->c.v  = BITS(w, 20, 14) << 2;
   }
   else if ((hi >> 23) == (0x59800000u >> 23) || (hi >> 23) == (0x49800000u >> 23)
         || ((hi & 0xfe800000u) == 0x32800000u))
   {
      d->op = OP_FFMA;
      d->b  = second(w, 1);
      d->c  = reg(w, 39);
   }
   if (d->op == OP_FFMA)
   {
      d->c.neg = (unsigned char)BITS(w, 49, 1);
      d->a.neg = (unsigned char)BITS(w, 48, 1);
      d->sat   = (unsigned char)BITS(w, 50, 1);
      return BITS(w, 51, 2) == 0;
   }
   /* compares are 5b, 4b and 36; the rest 5c, 4c and 38 */
   if ((hi & 0xff000000u) == 0x5b000000u || (hi & 0xff000000u) == 0x4b000000u
         || (hi & 0xfe000000u) == 0x36000000u)
   {
      unsigned k = (hi >> 20) & 15;
      d->pdst    = (unsigned char)BITS(w, 3, 3);
      d->pand    = (unsigned char)BITS(w, 39, 3);
      d->pandnot = (unsigned char)BITS(w, 42, 1);
      if (BITS(w, 45, 2) != 0 || BITS(w, 0, 3) != 7)
         return 0;
      if (k == 0xb)
      {
         d->op    = OP_FSETP;
         d->b     = second(w, 1);
         d->sub   = (unsigned char)BITS(w, 48, 4);
         d->a.neg = (unsigned char)BITS(w, 43, 1);
         d->a.abs = (unsigned char)BITS(w, 7, 1);
         d->b.neg = (unsigned char)BITS(w, 6, 1);
         d->b.abs = (unsigned char)BITS(w, 44, 1);
         return d->sub >= 1 && d->sub <= 6;
      }
      if (k == 6)
      {
         d->op  = OP_ISETP;
         d->b   = second(w, 0);
         d->sub = (unsigned char)BITS(w, 49, 3);
         return BITS(w, 48, 1) && d->sub >= 1 && d->sub <= 6;
      }
      return 0;
   }
   if (!((hi & 0xff000000u) == 0x5c000000u || (hi & 0xff000000u) == 0x4c000000u
            || (hi & 0xfe000000u) == 0x38000000u))
      return 0;
   /* bits 19 to 23 say which */
   switch ((alu & 0x1f) << 3)
   {
      case 0x58:
         d->op    = OP_FADD;
         d->b     = second(w, 1);
         d->sat   = (unsigned char)BITS(w, 50, 1);
         d->b.abs = (unsigned char)BITS(w, 49, 1);
         d->a.neg = (unsigned char)BITS(w, 48, 1);
         d->a.abs = (unsigned char)BITS(w, 46, 1);
         d->b.neg = (unsigned char)BITS(w, 45, 1);
         return 1;
      case 0x68:
         d->op    = OP_FMUL;
         d->b     = second(w, 1);
         d->sat   = (unsigned char)BITS(w, 50, 1);
         d->a.neg = (unsigned char)BITS(w, 48, 1);
         return BITS(w, 41, 3) == 0 && BITS(w, 39, 2) == 0;
      case 0x60:
         d->op    = OP_FMNMX;
         d->b     = second(w, 1);
         d->sub   = (unsigned char)BITS(w, 42, 1);     /* the larger */
         d->b.abs = (unsigned char)BITS(w, 49, 1);
         d->a.neg = (unsigned char)BITS(w, 48, 1);
         d->a.abs = (unsigned char)BITS(w, 46, 1);
         d->b.neg = (unsigned char)BITS(w, 45, 1);
         return BITS(w, 39, 3) == 7;
      case 0x98:
         d->op = OP_MOV;
         d->b  = second(w, 0);
         return BITS(w, 39, 4) == 15;
      case 0xb0:
         d->op    = OP_F2I;
         d->b     = second(w, 1);
         d->b.abs = (unsigned char)BITS(w, 49, 1);
         d->b.neg = (unsigned char)BITS(w, 45, 1);
         return BITS(w, 39, 2) == 3 && BITS(w, 8, 5) == 0x1a;  /* toward 0, 32 bits to 32 signed */
      case 0x18:
         d->op    = OP_ISCADD;
         d->b     = second(w, 0);
         d->a.neg = (unsigned char)BITS(w, 49, 1);
         d->b.neg = (unsigned char)BITS(w, 48, 1);
         d->sub   = (unsigned char)BITS(w, 39, 5);
         return 1;
      case 0x10:
         d->op    = OP_IADD;
         d->b     = second(w, 0);
         d->a.neg = (unsigned char)BITS(w, 49, 1);
         d->b.neg = (unsigned char)BITS(w, 48, 1);
         return !BITS(w, 50, 1) && !BITS(w, 43, 1);
      case 0x48:
         d->op = OP_SHL;
         d->b  = second(w, 0);
         return !BITS(w, 43, 1);
      case 0x40:
         d->op  = OP_LOP;
         d->b   = second(w, 0);
         d->sub = (unsigned char)BITS(w, 41, 2);
         return !BITS(w, 43, 1) && !BITS(w, 39, 2) && BITS(w, 48, 3) == 7;
      default:
         break;
   }
   return 0;
}

static void highest(mx_prog_t *p, unsigned reg, unsigned n)
{
   if (n < 2)
      n = 2;                    /* a texture's pair */
   if (reg != 255 && reg + n > p->nregs)
      p->nregs = reg + n > 256 ? 256 : reg + n;
}

mx_prog_t *mx_load(const unsigned char *sph, size_t size, int fragment, const char **why)
{
   mx_prog_t *p = (mx_prog_t *)calloc(1, sizeof(*p));
   const unsigned char *code = sph + SPH_SIZE;
   size_t i;
   int last = 0;
   *why = NULL;
   if (!p)
      return NULL;
   p->fragment = fragment;
   /* the header's program kind: 1 for a vertex's, 2 for a pixel's */
   if (size < SPH_SIZE + 32 || (sph[0] & 31) != (fragment ? 2 : 1))
      *why = "the shader's header is of another stage";
   for (i = 0; !*why && i + 8 <= size - SPH_SIZE && p->n < MAX_INS; i += 8)
   {
      uint64_t w;
      ins_t *d = &p->ins[p->n];
      memcpy(&w, code + i, 8);
      memset(d, 0, sizeof(*d));
      p->n++;
      /* one word in four says when the other three may start */
      if ((i & 31) == 0)
         continue;
      if (!decode(w, d, (int)i))
      {
         /* what lies after the end is padding */
         if (last)
         {
            memset(d, 0, sizeof(*d));
            continue;
         }
         *why = "an instruction maxwell.c does not know";
         break;
      }
      if (d->op == OP_EXIT && d->pred == 7)
         last = 1;
      highest(p, d->dst, d->size);
      highest(p, d->dst2, 2);
      highest(p, d->a.n, 1);
      highest(p, d->b.n, 1);
      highest(p, d->c.n, 1);
      if (d->op == OP_IPA && d->off / 4 < MX_ATTRS)
      {
         unsigned k;
         for (k = 0; k < p->nused && p->used[k] != d->off / 4; k++)
            ;
         if (k == p->nused)
            p->used[p->nused++] = (unsigned short)(d->off / 4);
      }
   }
   if (p->nregs < 4)
      p->nregs = 4;             /* the colour's */
   if (!*why && !last)
      *why = "the shader does not end";
   if (*why)
   {
      free(p);
      return NULL;
   }
   return p;
}

void mx_free(mx_prog_t *p) { free(p); }

unsigned mx_inputs(const mx_prog_t *p, unsigned short used[MX_ATTRS])
{
   memcpy(used, p->used, sizeof(p->used));
   return p->nused;
}

#define EACH for (l = 0; l < MX_LANES; l++)

static float ftz(float f)
{
   return fabsf(f) < 1.17549435e-38f ? 0.0f : f;
}

/* an operand's value in every lane, in `v` or where it is already; NULL
 * when it is out of its buffer */
static const mx_reg_t *fetch(const mx_env_t *env, const mx_reg_t *r, const opnd_t *o, mx_reg_t *v, int flt)
{
   int l;
   if (o->at == AT_REG && o->n != 255 && !o->neg && !o->abs)
      return &r[o->n];          /* what is in a register was flushed as it came */
   if (o->at == AT_REG)
   {
      if (o->n == 255)
         memset(v, 0, sizeof(*v));
      else
         *v = r[o->n];
   }
   else
   {
      uint32_t w = o->v;
      if (o->at == AT_CB)
      {
         if (o->n >= MX_CBUFS || !env->cb[o->n] || o->v + 4 > env->cb_size[o->n])
            return NULL;
         memcpy(&w, env->cb[o->n] + o->v, 4);
      }
      EACH v->u[l] = w;
   }
   if (flt)
   {
      if (o->abs)
         EACH v->u[l] &= 0x7fffffffu;
      if (o->neg)
         EACH v->u[l] ^= 0x80000000u;
   }
   else if (o->neg)
      EACH v->u[l] = 0u - v->u[l];
   return v;
}

static int compare(unsigned sub, float a, float b)
{
   switch (sub)
   {
      case 1: return a < b;
      case 2: return a == b;
      case 3: return a <= b;
      case 4: return a > b;
      case 5: return a < b || a > b;
      default: return a >= b;
   }
}

static int icompare(unsigned sub, int32_t a, int32_t b)
{
   switch (sub)
   {
      case 1: return a < b;
      case 2: return a == b;
      case 3: return a <= b;
      case 4: return a > b;
      case 5: return a != b;
      default: return a >= b;
   }
}

unsigned mx_run(const mx_prog_t *p, const mx_env_t *env, unsigned mask,
      mx_reg_t color[4], const char **why)
{
   mx_reg_t r[256];
   unsigned pr[8], alive = mask;
   int stack[16], sp = 0, pc = 0, l;
   unsigned steps = 0;

   memset(r, 0, p->nregs * sizeof(r[0]));
   memset(pr, 0, sizeof(pr));
   pr[7] = 0xffffffffu;
   while (pc >= 0 && pc < (int)p->n)
   {
      const ins_t *d = &p->ins[pc++];
      unsigned on;
      mx_reg_t ta, tb, tc, v;
      const mx_reg_t *a, *b, *c;
      int flt;
      if (d->op == OP_NOP)
         continue;
      if (++steps > 100000)
      {
         *why = "the shader does not come to an end";
         return 0;
      }
      on = (d->prednot ? ~pr[d->pred] : pr[d->pred]) & alive;
      if (d->op >= OP_KIL)
      {
         /* pixels part only by being killed: no shader here branches
          * on what differs between them */
         if (d->op == OP_KIL)
         {
            alive &= ~on;
            if (!alive)
               return 0;
            continue;
         }
         if (!on)
            continue;
         if (on != alive)
         {
            *why = "pixels go different ways";
            return 0;
         }
         if (d->op == OP_EXIT)
            break;
         if (d->op == OP_PBK)
         {
            if (sp == 16)
               break;
            stack[sp++] = d->target / 8;
         }
         else if (d->op == OP_BRA)
            pc = d->target / 8;
         else
         {
            if (!sp)
            {
               *why = "a break out of nothing";
               return 0;
            }
            pc = stack[--sp];
         }
         continue;
      }
      flt = d->op == OP_FADD || d->op == OP_FMUL || d->op == OP_FFMA || d->op == OP_FMNMX
         || d->op == OP_FSETP || d->op == OP_MUFU || d->op == OP_F2I;
      if (!(a = fetch(env, r, &d->a, &ta, flt)) || !(b = fetch(env, r, &d->b, &tb, flt))
            || !(c = fetch(env, r, &d->c, &tc, flt)))
      {
         *why = "a constant is read past the end of its buffer";
         return 0;
      }
      switch (d->op)
      {
         case OP_MOV:  v = *b; break;
         case OP_FADD: EACH v.f[l] = ftz(a->f[l] + b->f[l]); break;
         case OP_FMUL: EACH v.f[l] = ftz(a->f[l] * b->f[l]); break;
         case OP_FFMA: EACH v.f[l] = ftz(fmaf(a->f[l], b->f[l], c->f[l])); break;
         case OP_FMNMX:
            if (d->sub)
               EACH v.f[l] = a->f[l] != a->f[l] || a->f[l] < b->f[l] ? b->f[l] : a->f[l];
            else
               EACH v.f[l] = a->f[l] != a->f[l] || a->f[l] > b->f[l] ? b->f[l] : a->f[l];
            break;
         case OP_MUFU:
            EACH v.f[l] = d->sub == 4 ? 1.0f / a->f[l] : d->sub == 5 ? 1.0f / sqrtf(a->f[l]) : sqrtf(a->f[l]);
            break;
         case OP_F2I:
            EACH v.i[l] = b->f[l] != b->f[l] ? 0 : b->f[l] >= 2147483648.0f ? 0x7fffffff
               : b->f[l] <= -2147483648.0f ? (-0x7fffffff - 1) : (int32_t)b->f[l];
            break;
         case OP_IADD:   EACH v.u[l] = a->u[l] + b->u[l]; break;
         case OP_ISCADD: EACH v.u[l] = (a->u[l] << d->sub) + b->u[l]; break;
         case OP_SHL:    EACH v.u[l] = b->u[l] < 32 ? a->u[l] << b->u[l] : 0; break;
         case OP_LOP:
            EACH v.u[l] = d->sub == 0 ? a->u[l] & b->u[l] : d->sub == 1 ? a->u[l] | b->u[l]
               : d->sub == 2 ? a->u[l] ^ b->u[l] : b->u[l];
            break;
         case OP_LDC:
            memset(&v, 0, sizeof(v));
            EACH if (on & (1u << l))
            {
               uint32_t at = a->u[l] + d->off;
               if (d->b.n >= MX_CBUFS || !env->cb[d->b.n] || at + 4 > env->cb_size[d->b.n] || at + 4 < 4)
               {
                  *why = "a constant is read past the end of its buffer";
                  return 0;
               }
               memcpy(&v.u[l], env->cb[d->b.n] + at, 4);
            }
            break;
         case OP_FSETP:
         case OP_ISETP:
         {
            unsigned m = 0, also = d->pandnot ? ~pr[d->pand] : pr[d->pand];
            if (d->op == OP_FSETP)
               EACH m |= (unsigned)compare(d->sub, a->f[l], b->f[l]) << l;
            else
               EACH m |= (unsigned)icompare(d->sub, a->i[l], b->i[l]) << l;
            if (d->pdst != 7)
               pr[d->pdst] = (pr[d->pdst] & ~on) | (m & also & on);
            continue;
         }
         case OP_IPA:
            v = env->in[d->off / 4];
            if (d->sub == 1)
               EACH v.f[l] = v.f[l] * b->f[l];
            break;
         case OP_ALD:
         case OP_AST:
         {
            unsigned k;
            for (k = 0; k < d->size; k++)
            {
               unsigned w = d->off / 4 + k, n = d->dst + k;
               if (d->op == OP_ALD)
                  EACH { if (on & (1u << l)) r[n].u[l] = env->in[w].u[l]; }
               else
                  EACH { if (on & (1u << l)) env->out[w].u[l] = n >= 255 ? 0 : r[n].u[l]; }
            }
            continue;
         }
         case OP_TEXS:
         {
            /* which channels go where: with a second pair of registers,
             * RGB, RGA, RBA, GBA or all; without, one or two */
            static const char *const many[8] = { "rgb", "rga", "rba", "gba", "rgba", "", "", "" };
            static const char *const few[8]  = { "r", "g", "b", "a", "rg", "ra", "ga", "ba" };
            const char *ch = d->dst2 != 255 ? many[d->sub] : few[d->sub];
            mx_reg_t t[4];
            unsigned k;
            if (d->tex < TEX_BASE(p->fragment) || d->tex >= TEX_BASE(p->fragment) + 32)
            {
               *why = "a texture that is none of the stage's";
               return 0;
            }
            env->sample(env->user, d->tex - TEX_BASE(p->fragment), on, a->f, b->f, t);
            for (k = 0; ch[k]; k++)
            {
               unsigned n = k < 2 ? d->dst + k : d->dst2 + k - 2;
               const mx_reg_t *s = &t[ch[k] == 'r' ? 0 : ch[k] == 'g' ? 1 : ch[k] == 'b' ? 2 : 3];
               if (n < 255)
                  EACH { if (on & (1u << l)) r[n].u[l] = s->u[l]; }
            }
            continue;
         }
         default:
            v = *a;
            break;
      }
      if (d->sat)
         EACH v.f[l] = v.f[l] > 1.0f ? 1.0f : v.f[l] > 0.0f ? v.f[l] : 0.0f;
      if (d->dst != 255)
      {
         if (on == (1u << MX_LANES) - 1)
            r[d->dst] = v;
         else
            EACH { if (on & (1u << l)) r[d->dst].u[l] = v.u[l]; }
      }
   }
   if (color)
      memcpy(color, r, 4 * sizeof(mx_reg_t));
   return alive;
}
