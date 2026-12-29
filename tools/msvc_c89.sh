#!/bin/sh
# tools/msvc_c89.sh: compiles what the Visual C++ 2005 build compiles, all of
# it, and fails on what that compiler does not know: a declaration after a
# statement or in a for, C99's initializers, arrays of variable length,
# inline (INLINE is for that), __func__, a function never declared.  The files
# and defines are the Makefile's own for platform=windows_msvc2005_x86.
# (-B: also where they are built already.)
# CC=i686-w64-mingw32-gcc sees the Windows parts of them.
cd "$(dirname "$0")/.." || exit 1
CC=${CC:-gcc}
list=$(make -n -B platform=windows_msvc2005_x86 GIT_VERSION= 2>/dev/null | grep ' -c ' | grep '^cl\.exe')
files=$(echo "$list" | sed 's/.* //' | sort -u)
count=$(echo "$files" | grep -c '\.c$')
if [ "$count" -lt 150 ]; then
   echo "FAILED: the Makefile names $count files for Visual C++ 2005"
   exit 1
fi
defs=$(echo "$list" | head -n 1 | tr ' ' '\n' | grep '^-DHAVE_\|^-DNDEBUG' | tr '\n' ' ')
# a function of Windows, which only its compiler has
case $CC in *mingw*) ;; *) defs=$(echo "$defs" | sed 's/-DHAVE_STRLWR//') ;; esac
# not in that build, which has no hardware renderers, and held to the same;
# hw-renderers.yml has the renderers themselves
more="src/hw/hw_main.c src/hw/hw_scene.c src/hw/hw_tex.c"
count=$((count + 3))
bad=0
for f in $files $more; do
   case $f in src/hw/*) hw=-DHAVE_HW_RENDER ;; *) hw= ;; esac
   # a file may have an inline of its own for that compiler
   inl=-Dinline=no_inline_in_msvc
   grep -q '^#define inline __inline' "$f" && inl=
   out=$(LC_ALL=C $CC -std=gnu89 -pedantic -fsyntax-only $defs $hw -DINLINE=__inline \
      $inl -D__func__=no_func_in_msvc \
      -I. -Isrc -Ilibretro/libretro-common/include \
      -Wno-long-long -Wno-variadic-macros -Wno-overlength-strings \
      -Werror=declaration-after-statement -Werror=vla -Werror=implicit-function-declaration "$f" 2>&1 \
      | grep 'error:\|subobject to initialize\|compound literals\|flexible array\|obsolete use of designated')
   if [ -n "$out" ]; then
      echo "$out"
      bad=1
   fi
done
[ $bad = 0 ] || { echo "FAILED: Visual C++ 2005 does not compile these"; exit 1; }
echo "$count files, as Visual C++ 2005 takes them"
