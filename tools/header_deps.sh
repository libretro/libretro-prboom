#!/bin/sh
# A changed header builds again every object made from it, and a changed
# Makefile all of them.  Run in a tree that is built; pass make's arguments.
# Without it hw_main.o and hw_scene.o were linked with two sizes of
# hw_ctx_t, and the core wrote through a pointer that was not one.
MAKE=${MAKE:-make}
fail() { echo "FAILED: $1"; exit 1; }
# would $2 be compiled, had $1 changed
built() { h=$1; c=$2; shift 2; $MAKE -n -W "$h" "$@" 2>/dev/null | grep -q " $c\$"; }

$MAKE -n "$@" 2>/dev/null | grep -q '\.c$' && fail "a tree that is built is built again"
for f in hw_main hw_scene hw_tex; do
   built src/hw/hw_local.h src/hw/$f.c "$@" || fail "hw_local.h changed and $f.o is kept"
done
built src/hw/hw_rhi.h src/hw/hw_gl.c "$@" || fail "hw_rhi.h changed and hw_gl.o is kept"
built src/doomstat.h src/p_enemy.c "$@"   || fail "doomstat.h changed and p_enemy.o is kept"
for f in src/p_enemy.c libretro/libretro-common/formats/png/rpng.c; do
   built Makefile $f "$@" || fail "the Makefile changed and $f is not compiled"
done
built src/hw/hw_local.h src/p_enemy.c "$@" && fail "hw_local.h compiles what does not include it"
echo "headers: every object goes with its own"
